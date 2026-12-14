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

// Limits on the arguments execu() passes. Keep in sync with the kernel's
// exec_args.h.
#define MAX_ARGS 16       // argv entries, not counting the final NULL
#define MAX_ARG_BYTES 256 // all argument strings together, NULs included

// printf supports %d %u %x %s; integer arguments are read as 64-bit, so
// cast int values to int64_t/uint64_t when passing them.
int printf(const char *format, ...);

// ---  System calls.
int writeu(const char *buffer, size_t size);

void sleepu(uint64_t ticks);
void exitu(void);

// Wait for child process pid to exit. Returns pid, or -1 if pid is not a
// child of the caller.
int waitu(int pid);
unsigned char keyboard_readu(void);
int get_total_memoryu(void);

// Files live in the root of the FAT16 boot disk; names are 8.3, any case.
int openu(const char *path);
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
// Fill entry starting at cursor (0 to begin). Returns the next cursor, or 0
// when there are no more entries.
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
