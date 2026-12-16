/// @file
/// file.c - kernel file layer: descriptors for files on the FAT16 disk (over
/// ATA) and for the console.
///
/// A disk file's description holds its root directory slot, not a copy of its
/// entry. Reads, writes and size requests look the entry up again each time,
/// so a file written or emptied through one description is seen as it now is
/// through all the others. FAT cannot keep a removed file's clusters for the
/// processes still reading it, so an open file cannot be removed.
#include <stddef.h>
#include <stdbool.h>

#include "file.h"
#include "fat16.h"
#include "fat16_write.h"
#include "ata.h"
#include "process.h"
#include "memory.h" // IWYU pragma: keep

#include "klib.h"  // IWYU pragma: keep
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

/// @brief Mount the FAT16 partition of the ATA boot disk.
///
/// Boot cannot go on without it, so a missing disk or partition is fatal.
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

/// @brief Copy the directory entry of the file at path into out.
/// @param path Name of a file in the root directory.
/// @param[out] out The file's directory entry.
/// @return false if there is no such file or the disk fails.
static bool lookup(const char *path, struct fat16_dir_entry_t *out)
{
    int32_t index = fat16_find(&volume, path);
    return index >= 0 && fat16_entry(&volume, (uint32_t)index, out);
}

/// @brief Is fd an open descriptor of proc?
/// @param proc Process that owns the descriptor table.
/// @param fd Descriptor to check.
/// @return true if fd is in range and refers to an open file.
static bool is_valid_fd(const struct process_t *proc, int fd)
{
    return fd >= 0 && fd < MAX_FDS && proc->files[fd] != NULL;
}

/// @brief Find proc's lowest free descriptor.
/// @param proc Process whose descriptor table is searched.
/// @return The descriptor, or -1 if all MAX_FDS are in use.
static int find_free_fd(const struct process_t *proc)
{
    for (int fd = 0; fd < MAX_FDS; fd++) {
        if (proc->files[fd] == NULL) {
            return fd;
        }
    }
    return -1;
}

/// @brief Find an unused open-file description.
/// @return A description with ref_count 0, or NULL if all are in use.
static struct file_t *find_free_file(void)
{
    for (int i = 0; i < MAX_OPEN_FILES; i++) {
        if (open_files[i].ref_count == 0) {
            return &open_files[i];
        }
    }
    return NULL;
}

/// @brief Get the description behind a disk file's descriptor.
/// @param proc Process that owns the descriptor.
/// @param fd Descriptor to look up.
/// @return The description if fd is open on a disk file, else NULL.
static struct file_t *disk_file(const struct process_t *proc, int fd)
{
    if (!is_valid_fd(proc, fd) || proc->files[fd]->kind != FILE_DISK) {
        return NULL;
    }
    return proc->files[fd];
}

/// @brief Is any description open on a root directory slot?
/// @param index Root directory slot of a file.
/// @return true if some description refers to that slot.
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

/// @brief Start a description of the given kind on descriptor fd of proc.
/// @param proc Process that gets the descriptor.
/// @param fd Free descriptor of proc.
/// @param file Unused description to start.
/// @param kind Disk file or console.
/// @param index Root directory slot of a disk file; ignored for the console.
/// @return fd.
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

/// @brief Drop one reference to a description; it is free again at 0.
/// @param file Description in use.
static void put_file(struct file_t *file)
{
    ASSERT(file->ref_count > 0);
    file->ref_count--;
}

/// @brief Give init the console on descriptors 0, 1 and 2, sharing one
///        description.
/// @param proc init, whose descriptors 0-2 must be free.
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

/// @brief Open the root directory slot get_slot gives for path on the
///        lowest free descriptor.
/// @param proc Process that gets the descriptor.
/// @param path Name of a file in the root directory.
/// @param get_slot fat16_find to open an existing file, or fat16_create to
///        create or empty one.
/// @return The new descriptor, or -1. get_slot is only called once a
///         descriptor and a description are known to be free.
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

/// @brief Open the existing file at path.
/// @param proc Process that gets the descriptor.
/// @param path Name of a file in the root directory.
/// @return The lowest free descriptor, or -1.
int file_open(struct process_t *proc, const char *path)
{
    return open_slot(proc, path, fat16_find);
}

/// @brief Create the file at path, or empty it if it exists, and open it.
/// @param proc Process that gets the descriptor.
/// @param path Name of a file in the root directory.
/// @return The lowest free descriptor, or -1 (bad name, disk or directory
///         full, or no free descriptor).
int file_create(struct process_t *proc, const char *path)
{
    return open_slot(proc, path, fat16_create);
}

/// @brief Remove the file at path.
/// @param path Name of a file in the root directory.
/// @return 0, or -1 if it is missing or open, or the disk fails.
int file_remove(const char *path)
{
    int32_t index = fat16_find(&volume, path);

    if (index < 0 || is_open((uint32_t)index)) {
        return -1;
    }
    return fat16_remove(&volume, path) == 0 ? 0 : -1;
}

/// @brief Read from a disk file at its position, and advance the position.
/// @param proc Process that owns fd.
/// @param fd Descriptor of a disk file; the console cannot be read.
/// @param[out] buffer Kernel-accessible buffer of size bytes.
/// @param size Most bytes to read.
/// @return Bytes read (0 at the end of the file), or -1.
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

/// @brief Write at the position, growing the file as needed.
///
/// The position may not be past the end, which it can be if the file was
/// emptied while open. Console writes go to the screen.
/// @param proc Process that owns fd.
/// @param fd Descriptor to write to.
/// @param buffer Kernel-accessible data of size bytes.
/// @param size Bytes to write.
/// @return size, or -1; a write to a disk file is all or nothing.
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

/// @brief Get the current size of a disk file.
/// @param proc Process that owns fd.
/// @param fd Descriptor of a disk file.
/// @return The size in bytes, or -1 (also for the console).
int64_t file_size(struct process_t *proc, int fd)
{
    struct file_t *file = disk_file(proc, fd);
    struct fat16_dir_entry_t entry;

    if (file == NULL || !fat16_entry(&volume, file->index, &entry)) {
        return -1;
    }
    return (int64_t)entry.file_size;
}

/// @brief Close a descriptor, freeing its description with its last one.
/// @param proc Process that owns fd.
/// @param fd Descriptor to close.
/// @return 0, or -1 if fd is not open.
int file_close(struct process_t *proc, int fd)
{
    if (!is_valid_fd(proc, fd)) {
        return -1;
    }
    put_file(proc->files[fd]);
    proc->files[fd] = NULL;
    return 0;
}

/// @brief Give a forked child every descriptor of its parent.
///
/// Both then share each description, and so its position.
/// @param[out] child New process, with no open descriptors.
/// @param parent Process being forked.
void file_dup_all(struct process_t *child, const struct process_t *parent)
{
    for (int fd = 0; fd < MAX_FDS; fd++) {
        child->files[fd] = parent->files[fd];
        if (child->files[fd] != NULL) {
            child->files[fd]->ref_count++;
        }
    }
}

/// @brief Close every open descriptor of proc (when it exits).
/// @param proc Process whose descriptors are closed.
void file_close_all(struct process_t *proc)
{
    for (int fd = 0; fd < MAX_FDS; fd++) {
        if (proc->files[fd] != NULL) {
            file_close(proc, fd);
        }
    }
}

/// @brief Get the size of the file at path without opening it.
/// @param path Name of a file in the root directory.
/// @return The size in bytes, or -1 if it is missing or the disk fails.
int64_t file_stat_size(const char *path)
{
    struct fat16_dir_entry_t entry;

    if (!lookup(path, &entry)) {
        return -1;
    }
    return (int64_t)entry.file_size;
}

/// @brief Read a whole file into dst.
/// @param path Name of a file in the root directory.
/// @param[out] dst Buffer of max bytes.
/// @param max Largest file that is accepted.
/// @return The file's size, or -1 if it is missing, empty, larger than
///         max, or corrupt.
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

/// @brief Fill out with the first directory entry at or after cursor.
/// @param cursor Root directory index to start at (0 to begin).
/// @param[out] out The entry's name, size and attributes.
/// @return The cursor for the next call, 0 when there are no more entries,
///         or -1 if the disk fails.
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
