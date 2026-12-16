/// @file
/// memtest - exercises process memory for the end-to-end tests.
/// Each check prints "NAME: ok" or "NAME: bad". Two children are killed by
/// page faults on purpose, so the kernel reports two of them as well.
/// "memtest exit" exits at once; the leak check runs it through exec.
#include <stdbool.h>

#include "lib.h"

// Process memory, as in the kernel's memory.h: the stack takes the top
// USER_STACK_SIZE bytes below USER_END, and the page below it is never
// mapped, however big the program is.
#define USER_END 0x600000ULL
#define USER_STACK_SIZE (64 * 1024)
#define GUARD_BYTE (USER_END - USER_STACK_SIZE - 1)

// Several pages, and over 64 KiB: -mcmodel=large puts it in .lbss.
#define BSS_SIZE (17 * 4096)
#define DATA_VALUE 0x1234abcd
#define PATTERN 0x5a
#define CHILD_VALUE 77
#define FRAME_BYTES 512 // stack used by each level of the runaway recursion
#define PAGE_FAULT_STATUS (128 + 14)
#define MAX_CHILDREN 16 // more than the process table holds
#define EXIT_ARG "exit"

static unsigned char zeroed[BSS_SIZE];
static int initialized = DATA_VALUE;

/// @brief Print a check's result as "NAME: ok" or "NAME: bad".
/// @param name Name of the check.
/// @param ok Whether it passed.
static void report(const char *name, bool ok)
{
    printf("%s: %s\n", name, ok ? "ok" : "bad");
}

/// @brief Run fn in a child and wait for it.
/// @param fn Function the child runs; the child exits with 0 if it returns.
/// @return The child's exit status, or -1.
static int child_status(void (*fn)(void))
{
    int status = -1;
    int pid = forku();

    if (pid == 0) {
        fn();
        exitu(0);
    }
    if (pid < 0 || waitu(pid, &status) != pid) {
        return -1;
    }
    return status;
}

/// @brief Check that .bss is zero and writable and .data holds its initial
///        value.
static void check_static_data(void)
{
    bool zero = true;

    for (int i = 0; i < BSS_SIZE; i++) {
        zero = zero && zeroed[i] == 0;
        zeroed[i] = PATTERN;
    }
    report("bss is zeroed", zero && zeroed[BSS_SIZE - 1] == PATTERN);
    report("data is initialized", initialized == DATA_VALUE);
}

/// @brief Child of check_fork_copies_memory(): check the parent's values,
///        overwrite them and exit with CHILD_VALUE if they were right.
static void change_everything(void)
{
    bool saw_parent = zeroed[0] == PATTERN && initialized == DATA_VALUE;

    zeroed[0] = 0;
    initialized = 0;
    exitu(saw_parent ? CHILD_VALUE : 0);
}

/// @brief Check that a child sees the parent's memory, and its changes stay
///        its own.
static void check_fork_copies_memory(void)
{
    int status = child_status(change_everything);

    report("fork copies memory",
           status == CHILD_VALUE && zeroed[0] == PATTERN && initialized == DATA_VALUE);
}

/// @brief Write to the unmapped page below the stack, which must fault.
static void touch_guard_page(void)
{
    *(volatile unsigned char *)GUARD_BYTE = PATTERN;
}

/// @brief Recurse until the stack runs out.
/// @param depth Recursion depth; it never gets back to 0, so the recursion
///        does not stop.
static void recurse(int depth)
{
    volatile unsigned char frame[FRAME_BYTES];

    frame[0] = PATTERN;
    if (frame[0] == PATTERN && depth != 0) {
        recurse(depth + 1);
    }
}

/// @brief Overflow the stack into the guard page, which must fault.
static void overflow_stack(void)
{
    recurse(1);
}

/// @brief Check that touching the guard page, directly or by overflowing
///        the stack, kills a child with a page fault.
static void check_guard_page(void)
{
    report("guard page faults", child_status(touch_guard_page) == PAGE_FAULT_STATUS);
    report("stack overflow faults", child_status(overflow_stack) == PAGE_FAULT_STATUS);
}

/// @brief Check that buffers in the unmapped gap are refused rather than
///        faulting the kernel.
///
/// That includes one that runs from the gap into the stack. A refused wait
/// leaves the child to wait for.
static void check_system_calls_reject_the_gap(void)
{
    int status = -1;
    int pid = forku();
    bool ok;

    if (pid == 0) {
        exitu(0);
    }
    ok = writeu(STDOUT_FILENO, (const void *)GUARD_BYTE, 1) == -1 &&
         writeu(STDOUT_FILENO, (const void *)GUARD_BYTE, 2) == -1 &&
         pid > 0 && waitu(pid, (int *)GUARD_BYTE) == -1 &&
         waitu(pid, &status) == pid && status == 0;
    report("system calls reject the gap", ok);
}

/// @brief Fork until the kernel says no (out of memory or out of process
///        slots), then reap every child.
static void check_fork_fails_cleanly(void)
{
    int pids[MAX_CHILDREN];
    int count = 0;
    bool ok = true;

    while (count < MAX_CHILDREN) {
        int pid = forku();
        if (pid == 0) {
            exitu(0); // stays a zombie, memory and all, until reaped
        }
        if (pid < 0) {
            break;
        }
        pids[count++] = pid;
    }
    for (int i = 0; i < count; i++) {
        int status = -1;
        ok = waitu(pids[i], &status) == pids[i] && status == 0 && ok;
    }
    report("fork fails cleanly", ok && count > 0 && count < MAX_CHILDREN);
}

/// @brief Run "memtest exit", which exits at once.
static void exec_and_exit(void)
{
    char name[] = "memtest";
    char arg[] = EXIT_ARG;
    char *argv[] = { name, arg, NULL };

    execu(name, argv);
    exitu(EXIT_FAILURE);
}

/// @brief Check that exec, a failed exec and exit leave no memory behind.
/// @param start Free memory when memtest started.
static void check_exec_and_exit_free_memory(int64_t start)
{
    char *argv[] = { NULL };
    bool ok = child_status(exec_and_exit) == 0 && execu("nofile", argv) == -1;

    report("nothing leaks", ok && start > 0 && freememu() == start);
}

/// @brief memtest [exit]: run every check, or with "exit" just exit.
/// @param argc Number of arguments.
/// @param argv The program name, then optionally EXIT_ARG.
/// @return 0; the results are in the output.
int main(int argc, char *argv[])
{
    int64_t start = freememu();

    if (argc > 1 && strcmp(argv[1], EXIT_ARG) == 0) {
        return 0;
    }
    check_static_data();
    check_fork_copies_memory();
    check_guard_page();
    check_system_calls_reject_the_gap();
    check_fork_fails_cleanly();
    check_exec_and_exit_free_memory(start);
    return 0;
}
