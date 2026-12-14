#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "syscall.h"
#include "process.h"
#include "keyboard.h"
#include "memory.h"
#include "vm.h"
#include "file.h"
#include "exec_args.h"
#include "acpi.h"

// User programs call int 0x80 with rax = syscall number, rdi = argument
// count and rsi = pointer to an array of 64-bit arguments on their stack.
// Everything coming from user space is validated before use. Arguments
// declared narrower than 64 bits in lib.h have undefined upper bits, so
// handlers truncate them to the declared type first.

#define PATH_MAX_LEN 64
// How long shutdown waits for the power to go: a second, at the timer's
// 100 Hz (kernel.asm).
#define POWER_OFF_WAIT_TICKS 100

struct syscall_entry_t {
    SYSTEMCALL handler;
    int64_t arg_count;
};

static struct syscall_entry_t system_calls[SYS_COUNT];

// True if every byte of [addr, addr + size) is mapped user memory of the
// caller, so the kernel can touch it without faulting.
static bool is_user_range(uint64_t addr, uint64_t size)
{
    return is_user_mapped(current_process()->page_map, addr, size);
}

// Copy a NUL-terminated user string into dst (max bytes, including NUL).
static bool copy_user_string(char *dst, uint64_t src, size_t max)
{
    for (size_t i = 0; i < max; i++) {
        if (!is_user_range(src + i, 1)) {
            return false;
        }
        dst[i] = *(const char *)(src + i);
        if (dst[i] == '\0') {
            return true;
        }
    }
    return false;
}

// write(fd, buffer, size)
static int64_t
sys_write(int64_t *argptr)
{
    uint32_t size = (uint32_t)argptr[2];

    if (!is_user_range((uint64_t)argptr[1], size)) {
        return -1;
    }
    return file_write(current_process(), (int)argptr[0], (const void *)argptr[1], size);
}

// Let other processes run until count timer ticks have passed.
static void sleep_ticks(uint64_t count)
{
    uint64_t start = get_ticks();

    while (get_ticks() - start < count) {
        sleep(WAIT_TIMER);
    }
}

static int64_t
sys_sleep(int64_t* argptr)
{
    sleep_ticks((uint64_t)argptr[0]);
    return 0;
}

static int64_t
sys_exit(int64_t *argptr)
{
    exit((int)argptr[0]);
    return 0;
}

// wait(pid, status): status is a user pointer to an int, or 0.
static int64_t
sys_wait(int64_t *argptr)
{
    uint64_t status_ptr = (uint64_t)argptr[1];
    int status = 0;
    int pid;

    // Check before waiting, so a bad pointer never costs the child.
    if (status_ptr != 0 && !is_user_range(status_ptr, sizeof(int))) {
        return -1;
    }
    pid = wait((int)argptr[0], &status);
    if (pid > 0 && status_ptr != 0) {
        *(int *)status_ptr = status;
    }
    return pid;
}

static int64_t
sys_keyboard_read(int64_t *argptr)
{
    (void)argptr;
    return (unsigned char)read_key_buffer();
}

static int64_t sys_get_total_mem(int64_t *argptr)
{
    (void) argptr;
    return get_total_mem();
}

// free_memory(): bytes the kernel can still hand out.
static int64_t sys_free_mem(int64_t *argptr)
{
    (void)argptr;
    return (int64_t)get_free_mem();
}

// shutdown(): power the machine off. Returns -1 if it cannot, or if it is
// still running a second after being asked to.
static int64_t sys_shutdown(int64_t *argptr)
{
    struct acpi_s5_t s5;

    (void)argptr;
    if (acpi_find_s5(phys_to_virt, &s5) != ACPI_OK) {
        return -1;
    }
    acpi_enter_s5(&s5);
    sleep_ticks(POWER_OFF_WAIT_TICKS);
    return -1;
}

static int64_t sys_open(int64_t *argptr)
{
    char path[PATH_MAX_LEN];

    if (!copy_user_string(path, (uint64_t)argptr[0], sizeof(path))) {
        return -1;
    }
    return file_open(current_process(), path);
}

static int64_t sys_create(int64_t *argptr)
{
    char path[PATH_MAX_LEN];

    if (!copy_user_string(path, (uint64_t)argptr[0], sizeof(path))) {
        return -1;
    }
    return file_create(current_process(), path);
}

static int64_t sys_remove(int64_t *argptr)
{
    char path[PATH_MAX_LEN];

    if (!copy_user_string(path, (uint64_t)argptr[0], sizeof(path))) {
        return -1;
    }
    return file_remove(path);
}

static int64_t sys_read(int64_t *argptr)
{
    uint32_t size = (uint32_t)argptr[2];

    if (!is_user_range((uint64_t)argptr[1], size)) {
        return -1;
    }
    return file_read(current_process(), (int)argptr[0], (void *)argptr[1], size);
}

static int64_t sys_fsize(int64_t *argptr)
{
    return file_size(current_process(), (int)argptr[0]);
}

static int64_t sys_close(int64_t *argptr)
{
    return file_close(current_process(), (int)argptr[0]);
}

static int64_t sys_fork(int64_t *argptr)
{
    (void)argptr;
    return fork();
}

// Copy a NULL-terminated user argv array (0 means no arguments).
static bool copy_user_args(struct exec_args_t *args, uint64_t argv)
{
    char arg[EXEC_ARG_BYTES];

    exec_args_init(args);
    if (argv == 0) {
        return true;
    }
    // One slot more than the limit, for the terminating NULL.
    for (uint64_t i = 0; i <= EXEC_MAX_ARGS; i++) {
        uint64_t slot = argv + i * sizeof(uint64_t);
        uint64_t arg_ptr;

        if (!is_user_range(slot, sizeof(uint64_t))) {
            return false;
        }
        arg_ptr = *(const uint64_t *)slot;
        if (arg_ptr == 0) {
            return true;
        }
        if (!copy_user_string(arg, arg_ptr, sizeof(arg)) || !exec_args_push(args, arg)) {
            return false;
        }
    }
    return false;
}

static int64_t sys_exec(int64_t *argptr)
{
    // exec() wipes user memory, so take the path and arguments out first.
    char path[PATH_MAX_LEN];
    struct exec_args_t args;

    if (!copy_user_string(path, (uint64_t)argptr[0], sizeof(path)) ||
        !copy_user_args(&args, (uint64_t)argptr[1])) {
        return -1;
    }
    return exec(path, &args);
}

static int64_t sys_readdir(int64_t *argptr)
{
    int cursor = (int)argptr[0];

    if (cursor < 0 || !is_user_range((uint64_t)argptr[1], sizeof(struct dirent_t))) {
        return -1;
    }
    return file_readdir((uint32_t)cursor, (struct dirent_t *)argptr[1]);
}

static int64_t sys_getpid(int64_t *argptr)
{
    (void)argptr;
    return current_process()->pid;
}

static int64_t sys_procinfo(int64_t *argptr)
{
    int cursor = (int)argptr[0];

    if (cursor < 0 || !is_user_range((uint64_t)argptr[1], sizeof(struct procinfo_t))) {
        return -1;
    }
    return process_info((uint32_t)cursor, (struct procinfo_t *)argptr[1]);
}

static void register_call(enum syscall_nr_t nr, SYSTEMCALL handler, int64_t arg_count)
{
    system_calls[nr].handler = handler;
    system_calls[nr].arg_count = arg_count;
}

void init_system_call(void)
{
    register_call(SYS_WRITE, sys_write, 3);
    register_call(SYS_SLEEP, sys_sleep, 1);
    register_call(SYS_EXIT, sys_exit, 1);
    register_call(SYS_WAIT, sys_wait, 2);
    register_call(SYS_KEYBOARD_READ, sys_keyboard_read, 0);
    register_call(SYS_TOTAL_MEM, sys_get_total_mem, 0);
    register_call(SYS_OPEN, sys_open, 1);
    register_call(SYS_READ, sys_read, 3);
    register_call(SYS_FSIZE, sys_fsize, 1);
    register_call(SYS_CLOSE, sys_close, 1);
    register_call(SYS_FORK, sys_fork, 0);
    register_call(SYS_EXEC, sys_exec, 2);
    register_call(SYS_READDIR, sys_readdir, 2);
    register_call(SYS_GETPID, sys_getpid, 0);
    register_call(SYS_PROCINFO, sys_procinfo, 2);
    register_call(SYS_CREATE, sys_create, 1);
    register_call(SYS_REMOVE, sys_remove, 1);
    register_call(SYS_FREE_MEM, sys_free_mem, 0);
    register_call(SYS_SHUTDOWN, sys_shutdown, 0);
}

void system_call(struct trap_frame_t *tf)
{
    int64_t i = tf->rax;
    int64_t param_count = tf->rdi;
    uint64_t argptr = (uint64_t)tf->rsi;
    const struct syscall_entry_t *call;

    // rax holds syscall we look up in table.
    if (i < 0 || i >= SYS_COUNT || system_calls[i].handler == NULL) {
        tf->rax = -1;
        return;
    }

    call = &system_calls[i];
    if (param_count != call->arg_count ||
        (param_count > 0 && !is_user_range(argptr, (uint64_t)param_count * sizeof(int64_t)))) {
        tf->rax = -1;
        return;
    }

    tf->rax = call->handler((int64_t *)argptr);
}
