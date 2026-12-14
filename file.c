// file.c - kernel file layer: descriptors on top of the FAT16 ramdisk.
#include <stddef.h>
#include <stdbool.h>

#include "file.h"
#include "fat16.h"
#include "process.h"
#include "memory.h"
#include "klib.h"
#include "print.h"
#include "debug.h"

#define MAX_OPEN_FILES 64

// An open-file description, shared by every descriptor that refers to it.
struct file_t {
    const struct fat16_dir_entry_t *entry;
    uint32_t position;
    int ref_count;
};

static struct fat16_volume_t volume;
static struct file_t open_files[MAX_OPEN_FILES];

void init_fs(void)
{
    uint64_t disk = P2V(RAMDISK_BASE);

    if (!fat16_mount(&volume, (const uint8_t *)disk, get_ramdisk_size())) {
        printk("[FATAL] Boot disk has no valid FAT16 partition\n");
        ASSERT(0);
    }
    printk("File system: FAT16 ramdisk, %uKB\n", get_ramdisk_size() / 1024);
}

static const struct fat16_dir_entry_t *lookup(const char *path)
{
    int32_t index = fat16_find(&volume, path);
    return index == FAT16_NOT_FOUND ? NULL : fat16_entry(&volume, (uint32_t)index);
}

static bool is_valid_fd(const struct process_t *proc, int fd)
{
    return fd >= 0 && fd < MAX_FDS && proc->files[fd] != NULL;
}

static int find_free_fd(const struct process_t *proc)
{
    for (int fd = 0; fd < MAX_FDS; fd++) {
        if (proc->files[fd] == NULL) {
            return fd;
        }
    }
    return -1;
}

static struct file_t *find_free_file(void)
{
    for (int i = 0; i < MAX_OPEN_FILES; i++) {
        if (open_files[i].ref_count == 0) {
            return &open_files[i];
        }
    }
    return NULL;
}

static void put_file(struct file_t *file)
{
    ASSERT(file->ref_count > 0);
    file->ref_count--;
    if (file->ref_count == 0) {
        file->entry = NULL;
        file->position = 0;
    }
}

int file_open(struct process_t *proc, const char *path)
{
    int fd = find_free_fd(proc);
    struct file_t *file = find_free_file();
    const struct fat16_dir_entry_t *entry = lookup(path);

    if (fd < 0 || file == NULL || entry == NULL) {
        return -1;
    }

    file->entry = entry;
    file->position = 0;
    file->ref_count = 1;
    proc->files[fd] = file;
    return fd;
}

int64_t file_read(struct process_t *proc, int fd, void *buffer, uint32_t size)
{
    if (!is_valid_fd(proc, fd)) {
        return -1;
    }

    struct file_t *file = proc->files[fd];
    int64_t count = fat16_read(&volume, file->entry, file->position, buffer, size);
    if (count > 0) {
        file->position += (uint32_t)count;
    }
    return count;
}

int64_t file_size(struct process_t *proc, int fd)
{
    if (!is_valid_fd(proc, fd)) {
        return -1;
    }
    return (int64_t)proc->files[fd]->entry->file_size;
}

int file_close(struct process_t *proc, int fd)
{
    if (!is_valid_fd(proc, fd)) {
        return -1;
    }
    put_file(proc->files[fd]);
    proc->files[fd] = NULL;
    return 0;
}

void file_dup_all(struct process_t *child, const struct process_t *parent)
{
    for (int fd = 0; fd < MAX_FDS; fd++) {
        child->files[fd] = parent->files[fd];
        if (child->files[fd] != NULL) {
            child->files[fd]->ref_count++;
        }
    }
}

void file_close_all(struct process_t *proc)
{
    for (int fd = 0; fd < MAX_FDS; fd++) {
        if (proc->files[fd] != NULL) {
            file_close(proc, fd);
        }
    }
}

int64_t file_stat_size(const char *path)
{
    const struct fat16_dir_entry_t *entry = lookup(path);
    if (entry == NULL) {
        return -1;
    }
    return (int64_t)entry->file_size;
}

// Read a whole file into dst. Fails (-1) if it is missing, empty, larger
// than max, or corrupt.
int64_t file_load(const char *path, void *dst, uint32_t max)
{
    const struct fat16_dir_entry_t *entry = lookup(path);

    if (entry == NULL || entry->file_size == 0 || entry->file_size > max) {
        return -1;
    }
    if (fat16_read(&volume, entry, 0, dst, entry->file_size) != entry->file_size) {
        return -1;
    }
    return entry->file_size;
}

// Fill out with the first directory entry at or after cursor. Returns the
// cursor for the next call, or 0 when there are no more entries.
int file_readdir(uint32_t cursor, struct dirent_t *out)
{
    int32_t index = fat16_next_entry(&volume, cursor);
    char name[FAT16_PRINT_NAME_LEN];

    if (index == FAT16_NOT_FOUND) {
        return 0;
    }

    const struct fat16_dir_entry_t *entry = fat16_entry(&volume, (uint32_t)index);
    fat16_format_name(entry, name);
    memset(out, 0, sizeof(*out));
    memcpy(out->name, name, FAT16_PRINT_NAME_LEN);
    out->size = entry->file_size;
    out->attributes = entry->attributes;
    return index + 1;
}
