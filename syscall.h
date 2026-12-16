#ifndef _SYSCALL_H_
#define _SYSCALL_H_

/// @file
/// @brief System call numbers and the int 0x80 dispatcher (syscall.c).

#include "trap.h"

// System call numbers (rax). Keep in sync with lib/syscall.asm.
enum syscall_nr_t {
    SYS_WRITE = 0,
    SYS_SLEEP = 1,
    SYS_EXIT = 2,
    SYS_WAIT = 3,
    SYS_KEYBOARD_READ = 4,
    SYS_TOTAL_MEM = 5,
    SYS_OPEN = 6,
    SYS_READ = 7,
    SYS_FSIZE = 8,
    SYS_CLOSE = 9,
    SYS_FORK = 10,
    SYS_EXEC = 11,
    SYS_READDIR = 12,
    SYS_GETPID = 13,
    SYS_PROCINFO = 14,
    SYS_CREATE = 15,
    SYS_REMOVE = 16,
    SYS_FREE_MEM = 17,
    SYS_SHUTDOWN = 18,
    SYS_COUNT
};

typedef int64_t (*SYSTEMCALL)(int64_t *argptr);
void init_system_call(void);
void system_call(struct trap_frame_t *tf);

#endif
