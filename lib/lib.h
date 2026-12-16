#ifndef _LIB_H_
#define _LIB_H_

/// @file
/// @brief The user-space library: system call stubs (syscall.asm), printf
///        (print.c), memory (lib.asm) and string helpers (string.c).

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

/// @brief Print formatted text to STDOUT_FILENO.
///
/// Supports `%d` `%u` `%x` `%s`; integer arguments are read as 64-bit, so
/// cast int values to int64_t/uint64_t when passing them.
/// @param format Format string.
/// @param ... One argument per conversion.
/// @return Number of characters written, or -1.
int printf(const char *format, ...);
/// @brief Print formatted text to fd, e.g. errors to STDERR_FILENO.
///
/// Takes the same formats as printf.
/// @param fd Descriptor to write to.
/// @param format Format string.
/// @param ... One argument per conversion.
/// @return Number of characters written, or -1.
int dprintf(int fd, const char *format, ...);

// ---  System calls.
/// @brief Write to fd at its position (a file grows as needed).
/// @param fd Descriptor to write to.
/// @param buffer Data to write.
/// @param size Bytes to write.
/// @return size, or -1; a write to a file is all or nothing.
int64_t writeu(int fd, const void *buffer, uint32_t size);

/// @brief Let other programs run for a while.
/// @param ticks Timer ticks to sleep (100 per second).
void sleepu(uint64_t ticks);
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
/// @brief End this program. Never returns.
///
/// Returning status from main does the same.
/// @param status Goes to the parent's waitu(), e.g. EXIT_SUCCESS or
///        EXIT_FAILURE.
void exitu(int status);

/// @brief Wait for child process pid to exit.
/// @param pid PID of a child of the caller.
/// @param[out] status Receives its exit status; may be NULL.
/// @return pid, or -1 if pid is not a child of the caller or status is not
///         a valid pointer.
int waitu(int pid, int *status);
/// @brief Get this program's process ID.
/// @return The caller's PID.
int getpidu(void);
/// @brief Fill info with the first process at or after cursor.
/// @param cursor 0 to begin, then the value the last call returned.
/// @param[out] info The process's PID, parent, state and name.
/// @return The next cursor, or 0 when there are no more processes.
int procinfou(int cursor, struct procinfo_t *info);
/// @brief Wait for a key press.
/// @return The key's character.
unsigned char keyboard_readu(void);
/// @brief Get the amount of usable RAM.
/// @return Usable RAM in MiB.
int get_total_memoryu(void);
/// @brief Get the amount of free memory.
/// @return Bytes of memory the kernel can still hand out, in 4 KiB frames.
int64_t freememu(void);
/// @brief Power the machine off, the way its ACPI tables say.
/// @return Only returns (-1) if the machine cannot be powered off.
int shutdownu(void);

// Files live in the root of the FAT16 boot disk; names are 8.3, any case.
// Every descriptor can read and write. Calls that return a new fd use the
// lowest free one.
/// @brief Open the file at path.
/// @param path 8.3 name of a file in the root directory.
/// @return The new fd, or -1 if the file is missing or there is no free fd.
int openu(const char *path);
/// @brief Create the file at path, or empty it if it exists, and open it.
/// @param path 8.3 name of a file in the root directory.
/// @return The new fd, or -1 (bad name, disk or directory full, or no free
///         fd).
int createu(const char *path);
/// @brief Remove the file at path.
/// @param path 8.3 name of a file in the root directory.
/// @return 0, or -1 if it is missing or open.
int removeu(const char *path);
/// @brief Read from fd at its position.
/// @param fd Descriptor of a file; STDIN_FILENO cannot be read.
/// @param[out] buffer Room for size bytes.
/// @param size Most bytes to read.
/// @return Bytes read (0 at the end of the file), or -1.
int64_t readu(int fd, void *buffer, uint32_t size);
/// @brief Close fd.
/// @param fd Open descriptor.
/// @return 0, or -1 if fd is not open.
int closeu(int fd);

/// @brief Get size of file described by fd.
/// @param fd Descriptor of a file.
/// @return Its size in bytes, or -1 (also for the console).
int64_t fsizeu(int fd);
/// @brief Duplicate this program; the child shares its open files.
/// @return The child's PID in the parent and 0 in the child, or -1.
int forku(void);
/// @brief Replace this program with path.
/// @param path 8.3 name of a program in the root directory.
/// @param argv NULL-terminated list whose first entry is, by convention,
///        the program name; the new program gets it as
///        main(int argc, char *argv[]).
/// @return Only returns (-1) on failure.
int execu(const char *path, char *const argv[]);
/// @brief Fill entry with the first directory entry at or after cursor.
/// @param cursor 0 to begin, then the value the last call returned.
/// @param[out] entry The entry's name, size and attributes.
/// @return The next cursor, 0 when there are no more entries, or -1 if the
///         disk fails.
int readdiru(int cursor, struct dirent_t *entry);

// Memset functions for userspace...
/// @brief Fill size bytes at buffer with value (lib.asm).
/// @param[out] buffer Memory to fill.
/// @param value Byte value.
/// @param size Number of bytes.
void memset(void* buffer, char value, int size);
/// @brief Copy size bytes from src to dst; they may overlap (lib.asm).
/// @param[out] dst Destination.
/// @param src Source.
/// @param size Number of bytes.
void memmove(void* dst, void* src, int size);
/// @brief Copy size bytes from src to dst (lib.asm, the same code as
///        memmove, so overlap is fine).
/// @param[out] dst Destination.
/// @param src Source.
/// @param size Number of bytes.
void memcpy(void* dst, void* src, int size);
/// @brief Compare size bytes (lib.asm).
/// @param src1 First buffer.
/// @param src2 Second buffer.
/// @param size Number of bytes.
/// @return 0 if they are equal, 1 if not; not an ordering.
int memcmp(void* src1, void* src2, int size);

// Strings.
/// @brief Get the length of a string.
/// @param s NUL-terminated string.
/// @return Characters before the NUL.
size_t strlen(const char *s);
/// @brief Compare two strings byte by byte, as unsigned chars.
/// @param a First string.
/// @param b Second string.
/// @return Less than, equal to or greater than 0 as a sorts before, equal
///         to or after b.
int strcmp(const char *a, const char *b);
#endif
