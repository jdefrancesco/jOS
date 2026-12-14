#ifndef _LIB_H_
#define _LIB_H_

#include <stdint.h>
#include <stddef.h>

// One directory entry from readdiru(). Keep in sync with the kernel's file.h.
struct dirent_t {
    uint32_t size;
    uint32_t attributes;
    char name[16];
};

// One process from procinfou(). Keep in sync with the kernel's process.h.
#define NO_PARENT (-1)
struct procinfo_t {
    int32_t pid;
    int32_t parent; // NO_PARENT if none
    char state;     // 'R' running or ready, 'S' sleeping, 'Z' exited, 'I' starting
    char name[16];
};

// Limits on the arguments execu() passes. Keep in sync with the kernel's
// exec_args.h.
#define MAX_ARGS 16       // argv entries, not counting the final NULL
#define MAX_ARG_BYTES 256 // all argument strings together, NULs included

// Every program starts with the console on these descriptors.
#define STDIN_FILENO 0  // reads fail: use keyboard_readu() for keys
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
// Written to the console, a form feed clears the screen and starts again
// at the top left.
#define CLEAR_SCREEN "\f"

// printf supports %d %u %x %s; integer arguments are read as 64-bit, so
// cast int values to int64_t/uint64_t when passing them. printf writes to
// STDOUT_FILENO; dprintf writes to fd, e.g. errors to STDERR_FILENO.
int printf(const char *format, ...);
int dprintf(int fd, const char *format, ...);

// ---  System calls.
// Write to fd at its position (a file grows as needed). Returns size, or -1;
// a write to a file is all or nothing.
int64_t writeu(int fd, const void *buffer, uint32_t size);

void sleepu(uint64_t ticks);
// End this program; status goes to the parent's waitu(). Returning status
// from main does the same.
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
void exitu(int status);

// Wait for child process pid to exit and store its exit status in *status
// (status may be NULL). Returns pid, or -1 if pid is not a child of the
// caller or status is not a valid pointer.
int waitu(int pid, int *status);
int getpidu(void);
// Fill info with the first process at or after cursor (0 to begin).
// Returns the next cursor, or 0 when there are no more processes.
int procinfou(int cursor, struct procinfo_t *info);
unsigned char keyboard_readu(void);
int get_total_memoryu(void);
// Bytes of memory the kernel can still hand out, in 4 KiB frames.
int64_t freememu(void);
// Power the machine off, the way its ACPI tables say. Only returns (-1)
// if the machine cannot be powered off.
int shutdownu(void);

// Files live in the root of the FAT16 boot disk; names are 8.3, any case.
// Every descriptor can read and write. Calls that return a new fd use the
// lowest free one.
int openu(const char *path);
// Create the file at path, or empty it if it exists, and open it. Returns
// the fd, or -1 (bad name, disk or directory full, or no free fd).
int createu(const char *path);
// Remove the file at path. Returns 0, or -1 if it is missing or open.
int removeu(const char *path);
// read user space 
int64_t readu(int fd, void *buffer, uint32_t size);
// close userspace
int closeu(int fd);

// Get size of file described by fd
int64_t fsizeu(int fd);
// Returns the child's PID in the parent and 0 in the child, or -1.
int forku(void);
// Replace this program with path. argv is a NULL-terminated list whose
// first entry is, by convention, the program name; the new program gets it
// as main(int argc, char *argv[]). Only returns (-1) on failure.
int execu(const char *path, char *const argv[]);
// Fill entry starting at cursor (0 to begin). Returns the next cursor, 0
// when there are no more entries, or -1 if the disk fails.
int readdiru(int cursor, struct dirent_t *entry);

// Memset functions for userspace...
void memset(void* buffer, char value, int size);
void memmove(void* dst, void* src, int size);
void memcpy(void* dst, void* src, int size);
int memcmp(void* src1, void* src2, int size);

// Strings.
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
#endif
