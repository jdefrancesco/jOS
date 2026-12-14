// file.c - kernel file layer: descriptors for files on the FAT16 disk (over
// ATA) and for the console.
//
// A disk file's description holds its root directory slot, not a copy of its
// entry. Reads, writes and size requests look the entry up again each time,
// so a file written or emptied through one description is seen as it now is
// through all the others. FAT cannot keep a removed file's clusters for the
// processes still reading it, so an open file cannot be removed.
#include <stddef.h>
#include <stdbool.h>

#include "file.h"
#include "fat16.h"
#include "fat16_write.h"
#include "ata.h"
#include "process.h"
#include "memory.h"
#include "klib.h"
#include "print.h"
#include "debug.h"

#define MAX_OPEN_FILES 64
// Yellow, so program output stands out from the kernel's messages.
#define CONSOLE_COLOR 0xe

enum file_kind_t {
    FILE_DISK,
    FILE_CONSOLE, // writes go to the screen; reads are not supported
};

// An open-file description, shared by every descriptor that refers to it.
// It is free while ref_count is 0.
struct file_t {
    enum file_kind_t kind;
    uint32_t index; // root directory slot of a disk file
    uint32_t position;
    int ref_count;
};

// Finds a file's root directory slot (fat16_find), or makes one (fat16_create).
typedef int32_t (*slot_fn)(struct fat16_volume_t *vol, const char *path);

static struct fat16_volume_t volume;
static struct file_t open_files[MAX_OPEN_FILES];

void init_fs(void)
{
    struct fat16_disk_t disk = { ata_read, ata_init(), ata_write };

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

// The description behind fd if it is a disk file, else NULL.
static struct file_t *disk_file(const struct process_t *proc, int fd)
{
    if (!is_valid_fd(proc, fd) || proc->files[fd]->kind != FILE_DISK) {
        return NULL;
    }
    return proc->files[fd];
}

// Is any description open on root directory slot index?
static bool is_open(uint32_t index)
{
    for (int i = 0; i < MAX_OPEN_FILES; i++) {
        const struct file_t *file = &open_files[i];

        if (file->ref_count > 0 && file->kind == FILE_DISK && file->index == index) {
            return true;
        }
    }
    return false;
}

// Start a description of the given kind on descriptor fd of proc.
static int install(struct process_t *proc, int fd, struct file_t *file,
                   enum file_kind_t kind, uint32_t index)
{
    file->kind = kind;
    file->index = index;
    file->position = 0;
    file->ref_count = 1;
    proc->files[fd] = file;
    return fd;
}

static void put_file(struct file_t *file)
{
    ASSERT(file->ref_count > 0);
    file->ref_count--;
}

// Give init the console on descriptors 0, 1 and 2, sharing one description.
void file_open_console(struct process_t *proc)
{
    struct file_t *console = find_free_file();

    ASSERT(console != NULL);
    for (int fd = STDIN_FD; fd <= STDERR_FD; fd++) {
        ASSERT(proc->files[fd] == NULL);
    }
    install(proc, STDIN_FD, console, FILE_CONSOLE, 0);
    for (int fd = STDOUT_FD; fd <= STDERR_FD; fd++) {
        proc->files[fd] = console;
        console->ref_count++;
    }
}

// Open the root directory slot get_slot gives for path on the lowest free
// descriptor.
static int open_slot(struct process_t *proc, const char *path, slot_fn get_slot)
{
    int fd = find_free_fd(proc);
    struct file_t *file = find_free_file();

    // Check for room first, so create never empties a file it cannot open.
    if (fd < 0 || file == NULL) {
        return -1;
    }
    int32_t index = get_slot(&volume, path);
    if (index < 0) {
        return -1;
    }
    return install(proc, fd, file, FILE_DISK, (uint32_t)index);
}

int file_open(struct process_t *proc, const char *path)
{
    return open_slot(proc, path, fat16_find);
}

// Create the file at path, or empty it if it exists, and open it.
int file_create(struct process_t *proc, const char *path)
{
    return open_slot(proc, path, fat16_create);
}

// Remove the file at path. Fails if it is missing or open.
int file_remove(const char *path)
{
    int32_t index = fat16_find(&volume, path);

    if (index < 0 || is_open((uint32_t)index)) {
        return -1;
    }
    return fat16_remove(&volume, path) == 0 ? 0 : -1;
}

int64_t file_read(struct process_t *proc, int fd, void *buffer, uint32_t size)
{
    struct file_t *file = disk_file(proc, fd);
    struct fat16_dir_entry_t entry;

    if (file == NULL || !fat16_entry(&volume, file->index, &entry)) {
        return -1;
    }
    int64_t count = fat16_read(&volume, &entry, file->position, buffer, size);
    if (count > 0) {
        file->position += (uint32_t)count;
    }
    return count;
}

// Write at the position, growing the file as needed. The position may not be
// past the end, which it can be if the file was emptied while open.
int64_t file_write(struct process_t *proc, int fd, const void *buffer, uint32_t size)
{
    if (!is_valid_fd(proc, fd)) {
        return -1;
    }
    struct file_t *file = proc->files[fd];

    if (file->kind == FILE_CONSOLE) {
        write_screen(buffer, size, CONSOLE_COLOR);
        return size;
    }
    int64_t written = fat16_write(&volume, file->index, file->position, buffer, size);
    if (written < 0) {
        return -1;
    }
    file->position += (uint32_t)written;
    return written;
}

int64_t file_size(struct process_t *proc, int fd)
{
    struct file_t *file = disk_file(proc, fd);
    struct fat16_dir_entry_t entry;

    if (file == NULL || !fat16_entry(&volume, file->index, &entry)) {
        return -1;
    }
    return (int64_t)entry.file_size;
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
