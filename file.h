#ifndef _FILE_H
#define _FILE_H

/// @file
/// file - file descriptors over the FAT16 boot disk (via ATA) and the console.
///
/// Each process has MAX_FDS descriptor slots pointing at shared open-file
/// descriptions (struct file_t), which hold the position. fork() shares them
/// between parent and child, as on UNIX. init starts with the console on
/// descriptors 0, 1 and 2, and every process inherits them from it.
/// The functions are documented in file.c.

#include <stdint.h>

#define MAX_FDS 16
#define STDIN_FD 0
#define STDOUT_FD 1
#define STDERR_FD 2

struct process_t;
struct file_t;

// One directory entry as returned to user space by readdir.
// Keep in sync with lib/lib.h.
struct dirent_t {
    uint32_t size;
    uint32_t attributes;
    char name[16];
};

void init_fs(void);
void file_open_console(struct process_t *proc);
int file_open(struct process_t *proc, const char *path);
int file_create(struct process_t *proc, const char *path);
int file_remove(const char *path);
int64_t file_read(struct process_t *proc, int fd, void *buffer, uint32_t size);
int64_t file_write(struct process_t *proc, int fd, const void *buffer, uint32_t size);
int64_t file_size(struct process_t *proc, int fd);
int file_close(struct process_t *proc, int fd);
void file_dup_all(struct process_t *child, const struct process_t *parent);
void file_close_all(struct process_t *proc);
int64_t file_stat_size(const char *path);
int64_t file_load(const char *path, void *dst, uint32_t max);
int file_readdir(uint32_t cursor, struct dirent_t *out);

#endif
