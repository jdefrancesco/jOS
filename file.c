// file.c - kernel file layer: descriptors on top of FAT16 on the ATA disk.
#include <stddef.h>
#include <stdbool.h>

#include "file.h"
#include "fat16.h"
#include "ata.h"
#include "process.h"
#include "memory.h"
#include "klib.h"
#include "print.h"
#include "debug.h"

#define MAX_OPEN_FILES 64

// An open-file description, shared by every descriptor that refers to it.
struct file_t {
    struct fat16_dir_entry_t entry;
    uint32_t position;
    int ref_count;
};

static struct fat16_volume_t volume;
static struct file_t open_files[MAX_OPEN_FILES];

void init_fs(void)
{
    struct fat16_disk_t disk = { ata_read, ata_init(), NULL }; // read-only for now

    if (disk.sector_count == 0) {
        printk("[FATAL] No ATA disk on the primary bus\n");
        ASSERT(0);
    }
    if (!fat16_mount(&volume, &disk)) {
        printk("[FATAL] Boot disk has no valid FAT16 partition\n");
        ASSERT(0);
    }
    printk("File system: FAT16 on ATA disk, %uKB\n",
           (uint64_t)disk.sector_count * ATA_SECTOR_SIZE / 1024);
}

// Copy the directory entry of the file at path into out.
static bool lookup(const char *path, struct fat16_dir_entry_t *out)
{
    int32_t index = fat16_find(&volume, path);
    return index >= 0 && fat16_entry(&volume, (uint32_t)index, out);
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
        memset(&file->entry, 0, sizeof(file->entry));
        file->position = 0;
    }
}

int file_open(struct process_t *proc, const char *path)
{
    int fd = find_free_fd(proc);
    struct file_t *file = find_free_file();

    if (fd < 0 || file == NULL || !lookup(path, &file->entry)) {
        return -1;
    }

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
    int64_t count = fat16_read(&volume, &file->entry, file->position, buffer, size);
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
    return (int64_t)proc->files[fd]->entry.file_size;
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
    struct fat16_dir_entry_t entry;

    if (!lookup(path, &entry)) {
        return -1;
    }
    return (int64_t)entry.file_size;
}

// Read a whole file into dst. Fails (-1) if it is missing, empty, larger
// than max, or corrupt.
int64_t file_load(const char *path, void *dst, uint32_t max)
{
    struct fat16_dir_entry_t entry;

    if (!lookup(path, &entry) || entry.file_size == 0 || entry.file_size > max) {
        return -1;
    }
    if (fat16_read(&volume, &entry, 0, dst, entry.file_size) != entry.file_size) {
        return -1;
    }
    return entry.file_size;
}

// Fill out with the first directory entry at or after cursor. Returns the
// cursor for the next call, 0 when there are no more entries, or -1 if the
// disk fails.
int file_readdir(uint32_t cursor, struct dirent_t *out)
{
    int32_t index = fat16_next_entry(&volume, cursor);
    struct fat16_dir_entry_t entry;
    char name[FAT16_PRINT_NAME_LEN];

    if (index == FAT16_NOT_FOUND) {
        return 0;
    }
    if (index < 0 || !fat16_entry(&volume, (uint32_t)index, &entry)) {
        return -1;
    }

    fat16_format_name(&entry, name);
    memset(out, 0, sizeof(*out));
    memcpy(out->name, name, FAT16_PRINT_NAME_LEN);
    out->size = entry.file_size;
    out->attributes = entry.attributes;
    return index + 1;
}
