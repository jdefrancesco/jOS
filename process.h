#ifndef _PROCESS_H_
#define _PROCESS_H_

#include "trap.h"
#include "klib.h"
#include "file.h"
#include "exec_args.h"

struct process_t  {
    struct list_t *next;
    int pid;
    int state;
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

#define STACK_SIZE (2*1024*1024)
// For now only can have 10 processes heh.
#define NUM_PROC 10
#define PROC_UNUSED 0
#define PROC_INIT 1
#define PROC_RUNNING 2
#define PROC_READY 3
#define PROC_SLEEP 4
#define PROC_KILLED 5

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
void swap(uint64_t *prev, uint64_t next);
void sleep(int wait);
void wake_up(int wait);
int wait(int pid);
void exit(void);
int fork(void);
int exec(const char *path, const struct exec_args_t *args);
#endif
