#ifndef _PROCESS_H_
#define _PROCESS_H_

/// @file
/// @brief Processes and the scheduler. The C functions are documented in
///        process.c.

#include "trap.h"
#include "klib.h"
#include "file.h"
#include "exec_args.h"

#define PROC_NAME_LEN 16

struct process_t  {
    struct list_t *next;
    int pid;
    int state;
    // What the program was run as (lower case, truncated), for ps.
    char name[PROC_NAME_LEN];
    // Set by exit() for the parent's wait() to collect.
    int exit_status;
    // What a sleeping process waits for (a WAIT_* channel), or its own pid
    // once it is on the kill list waiting to be reaped.
    int wait;
    // PID of the process that may wait() for us, or NO_PARENT.
    int parent;
    uint64_t context;
    // PML4
    uint64_t page_map;
    // Kernel stack
    uint64_t stack;
    struct trap_frame_t *tf;
    // Open files, indexed by file descriptor.
    struct file_t *files[MAX_FDS];
};

struct process_control_t {
    struct process_t *curr_process;
    struct head_list_t ready_list;
    struct head_list_t wait_list;
    struct head_list_t kill_list;
};

struct tss_t {
    uint32_t res0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t res1;
    uint64_t ist1;
    uint64_t ist2;
    uint64_t ist3;
    uint64_t ist4;
    uint64_t ist5;
    uint64_t ist6;
    uint64_t ist7;
    uint64_t res2;
    uint16_t res3;
    uint16_t iopb;
}__attribute__((packed));

// Each process's kernel stack. The deepest system call path needs about
// 3 KiB (printk alone takes 1.3 KiB), so this leaves a wide margin.
#define KERNEL_STACK_SIZE (16 * 1024)
// For now only can have 10 processes heh.
#define NUM_PROC 10
#define PROC_UNUSED 0
#define PROC_INIT 1
#define PROC_RUNNING 2
#define PROC_READY 3
#define PROC_SLEEP 4
#define PROC_KILLED 5

// One process as reported to user space by SYS_PROCINFO. Keep in sync with
// lib/lib.h.
struct procinfo_t {
    int32_t pid;
    int32_t parent; // NO_PARENT if none
    char state;     // 'R' running or ready, 'S' sleeping, 'Z' exited, 'I' starting
    char name[PROC_NAME_LEN];
};

// Exit statuses the kernel chooses itself, following shell conventions.
#define EXIT_FAULT_BASE 128 // + the CPU exception vector, like a fatal signal

#define IDLE_PID 0
#define INIT_PID 1
// parent of init and of orphans, whose parent exited before them.
#define NO_PARENT (-1)
// Path of the first user process, loaded from the boot disk.
#define INIT_PATH "INIT"

// Wait channels passed to sleep()/wake_up().
#define WAIT_TIMER (-1)
#define WAIT_KEYBOARD (-2)
#define WAIT_EXIT (-3)

void init_process(void);
struct process_t *current_process(void);
void yield(void);
/// @brief Switch kernel stacks (trap_asm.asm).
///
/// Pushes the callee-saved registers, saves rsp in *prev, loads next as
/// rsp and pops the registers saved there. Returns on the new stack; the
/// old one resumes when something swaps back to it.
/// @param[out] prev Where to save the current context.
/// @param next Context to resume, saved by an earlier swap.
void swap(uint64_t *prev, uint64_t next);
void sleep(int wait);
void wake_up(int wait);
int wait(int pid, int *status);
void exit(int status);
int process_info(uint32_t cursor, struct procinfo_t *out);
int fork(void);
int exec(const char *path, const struct exec_args_t *args);
#endif
