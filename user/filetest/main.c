/// @file
/// filetest - exercises the file system calls for the end-to-end tests.
/// Each check prints "NAME: ok" or "NAME: bad". The files it makes are
/// removed again, so the disk is left as it was found.
#include <stdbool.h>

#include "lib.h"

#define FILE_A "fta.txt"
#define FILE_B "ftb.txt"
#define BIG_SIZE 5000 // several clusters
#define TAIL_SIZE 100
#define DATA_SIZE (BIG_SIZE + TAIL_SIZE)
#define ALPHABET_LEN 26
#define PATTERN_STEP 7
#define MAX_FDS 16 // MAX_FDS in the kernel's file.h
#define BAD_FD 99
#define HUGE_SIZE 0x7fffffffu // more than a process's memory
#define KERNEL_ADDRESS 0xffff800000200000ULL // not user memory
#define TOO_LONG_NAME "toolongname.txt"
#define MISSING_NAME "nofile.txt"

/// @brief Print a check's result as "NAME: ok" or "NAME: bad".
/// @param name Name of the check.
/// @param ok Whether it passed.
static void report(const char *name, bool ok)
{
    printf("%s: %s\n", name, ok ? "ok" : "bad");
}

/// @brief Fill buffer with a repeating pattern of lower-case letters.
/// @param[out] buffer Buffer to fill.
/// @param size Its size in bytes.
static void fill(char *buffer, uint32_t size)
{
    for (uint32_t i = 0; i < size; i++) {
        buffer[i] = (char)('a' + (i * PATTERN_STEP) % ALPHABET_LEN);
    }
}

/// @brief Read from fd's position to the end, up to max bytes.
/// @param fd Descriptor to read.
/// @param[out] buffer Room for max bytes.
/// @param max Most bytes to read.
/// @return The count, or -1.
static int64_t read_all(int fd, char *buffer, uint32_t max)
{
    int64_t total = 0;
    int64_t count = 0;

    while (total < max && (count = readu(fd, buffer + total, max - (uint32_t)total)) > 0) {
        total += count;
    }
    return count < 0 ? -1 : total;
}

/// @brief Check that the console descriptors write to the screen and cannot
///        be read.
static void check_console(void)
{
    char byte = 0;
    bool ok = readu(STDIN_FILENO, &byte, 1) == -1 &&
              fsizeu(STDOUT_FILENO) == -1 &&
              writeu(STDOUT_FILENO, &byte, 0) == 0 &&
              writeu(STDERR_FILENO, &byte, 0) == 0;

    report("console", ok);
}

/// @brief Check that createu() makes an empty file.
/// @return The descriptor of a new, empty FILE_A, or -1.
static int check_create(void)
{
    int fd = createu(FILE_A);

    report("create", fd > STDERR_FILENO && fsizeu(fd) == 0);
    return fd;
}

/// @brief Check two writes, the second continuing where the first ended.
/// @param fd Descriptor of the empty FILE_A.
/// @param data DATA_SIZE bytes to write.
static void check_write(int fd, char *data)
{
    bool ok = writeu(fd, data, BIG_SIZE) == BIG_SIZE &&
              fsizeu(fd) == BIG_SIZE &&
              writeu(fd, data + BIG_SIZE, TAIL_SIZE) == TAIL_SIZE &&
              fsizeu(fd) == DATA_SIZE;

    report("write", ok);
}

/// @brief Check that FILE_A, opened afresh, reads back what was written.
/// @param data The DATA_SIZE bytes check_write() wrote.
static void check_read_back(char *data)
{
    char buffer[DATA_SIZE + 1];
    int fd = openu(FILE_A);
    bool ok = fd >= 0 &&
              read_all(fd, buffer, sizeof(buffer)) == DATA_SIZE &&
              memcmp(buffer, data, DATA_SIZE) == 0;

    closeu(fd);
    report("read back", ok);
}

/// @brief Check that a child's write moves the position its parent sees:
///        they share it.
static void check_fork_shares_position(void)
{
    char buffer[4];
    int status = -1;
    int fd = createu(FILE_B);
    int pid = fd < 0 ? -1 : forku();

    if (pid == 0) {
        exitu(writeu(fd, "a", 1) == 1 ? EXIT_SUCCESS : EXIT_FAILURE);
    }
    bool ok = pid > 0 && waitu(pid, &status) == pid && status == EXIT_SUCCESS &&
              writeu(fd, "b", 1) == 1;
    closeu(fd);

    fd = openu(FILE_B);
    ok = ok && fd >= 0 && read_all(fd, buffer, sizeof(buffer)) == 2 &&
         memcmp(buffer, "ab", 2) == 0;
    closeu(fd);
    ok = removeu(FILE_B) == 0 && ok;
    report("fork shares the position", ok);
}

/// @brief Check that creating a file that is open elsewhere empties it for
///        every descriptor.
/// @param writer Descriptor whose position is then past the end, where
///        nothing can be written.
static void check_create_empties_open_file(int writer)
{
    char byte = 0;
    int reader = openu(FILE_A);
    int again = createu(FILE_A);
    bool ok = reader >= 0 && again >= 0 &&
              fsizeu(reader) == 0 && readu(reader, &byte, 1) == 0 &&
              writeu(writer, &byte, 1) == -1 &&
              writeu(again, "x", 1) == 1 && fsizeu(writer) == 1;

    closeu(reader);
    closeu(again);
    report("create empties an open file", ok);
}

/// @brief Check that an open file cannot be removed and a closed one can,
///        once.
/// @param fd The last open descriptor of FILE_A; it is closed.
static void check_remove(int fd)
{
    bool ok = removeu(FILE_A) == -1;

    closeu(fd);
    ok = ok && removeu(FILE_A) == 0 && openu(FILE_A) == -1 && removeu(FILE_A) == -1;
    report("remove", ok);
}

/// @brief Check that bad descriptors, pointers and names are refused
///        without touching the file.
static void check_bad_requests(void)
{
    char byte = 0;
    int fd = createu(FILE_A);
    bool ok = fd >= 0 &&
              writeu(BAD_FD, &byte, 1) == -1 &&
              writeu(-1, &byte, 1) == -1 &&
              writeu(fd, (const void *)KERNEL_ADDRESS, 1) == -1 &&
              writeu(fd, &byte, HUGE_SIZE) == -1 &&
              createu((const char *)KERNEL_ADDRESS) == -1 &&
              removeu((const char *)KERNEL_ADDRESS) == -1 &&
              createu(TOO_LONG_NAME) == -1 &&
              createu("") == -1 &&
              removeu(MISSING_NAME) == -1 &&
              fsizeu(fd) == 0; // nothing reached the file

    closeu(fd);
    ok = ok && writeu(fd, &byte, 1) == -1; // closed
    ok = removeu(FILE_A) == 0 && ok;
    report("bad requests", ok);
}

/// @brief Check that, with every descriptor in use, create fails before it
///        empties the file.
static void check_create_needs_free_fd(void)
{
    int fds[MAX_FDS];
    int count = 0;
    int fd = createu(FILE_A);
    bool ok = fd >= 0 && writeu(fd, "x", 1) == 1;

    while (count < MAX_FDS && (fds[count] = openu(FILE_A)) >= 0) {
        count++;
    }
    ok = ok && createu(FILE_A) == -1 && fsizeu(fd) == 1;
    while (count > 0) {
        closeu(fds[--count]);
    }
    closeu(fd);
    ok = removeu(FILE_A) == 0 && ok;
    report("create needs a free fd", ok);
}

/// @brief filetest: run every check in order.
/// @return 0; the results are in the output.
int main(void)
{
    char data[DATA_SIZE];
    int fd;

    fill(data, sizeof(data));
    check_console();
    fd = check_create();
    check_write(fd, data);
    check_read_back(data);
    check_fork_shares_position();
    check_create_empties_open_file(fd);
    check_remove(fd);
    check_bad_requests();
    check_create_needs_free_fd();
    return 0;
}
