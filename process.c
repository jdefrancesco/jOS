/// @file
/// @brief Processes: the process table, scheduling, fork, exec, exit and
///        wait.
#include <stddef.h>

#include "klib.h"
#include "process.h"
#include "trap.h"
#include "memory.h"
#include "vm.h"
#include "print.h"
#include "debug.h"
#include "file.h"
#include "exec_args.h"

// Ring 3 selectors (see the GDT in kernel.asm) and initial user RFLAGS.
#define USER_CS (0x10 | 3)
#define USER_SS (0x18 | 3)
#define USER_RFLAGS 0x202 // Interrupt flag is set when we get to user mode.
// Callee-saved registers swap() pops before it returns.
#define SWAP_SAVED_REGS 6
// The boot stack kmain runs on, which the idle process keeps using.
#define BOOT_STACK_TOP 0xffff800000200000

extern struct tss_t tss;
static struct process_t process_table[NUM_PROC];
// One kernel stack per process slot. The idle process (slot 0) keeps the
// boot stack, so its entry goes unused.
static uint8_t kernel_stacks[NUM_PROC][KERNEL_STACK_SIZE] __attribute__((aligned(16)));
static struct process_control_t pc;

// Next PID to hand out; 0 is the idle process.
static int next_pid = INIT_PID;

/// @brief Make traps from user mode enter on proc's kernel stack.
/// @param proc Process about to run.
static void set_tss(struct process_t *proc)
{
    tss.rsp0 = proc->stack + KERNEL_STACK_SIZE;
}

/// @brief Find a free slot in the process table.
/// @return The first PROC_UNUSED slot, or NULL if the table is full.
static struct process_t* find_unused_process(void)
{
    struct process_t *process = NULL;

    for (int i = 0; i < NUM_PROC; i++) {
        if (process_table[i].state == PROC_UNUSED) {
            process = &process_table[i];
            break;
        }
    }

    return process;
}

/// @brief Look a process up by PID.
/// @param pid PID to find.
/// @return The process, exited ones included, or NULL if there is none.
static struct process_t *find_process(int pid)
{
    for (int i = 0; i < NUM_PROC; i++) {
        if (process_table[i].state != PROC_UNUSED && process_table[i].pid == pid) {
            return &process_table[i];
        }
    }
    return NULL;
}

/// @brief Record what a process was run as, for ps.
///
/// The name is kept in lower case (FAT names are not case sensitive) and
/// truncated to fit.
/// @param proc Process to name.
/// @param name Path it was run as.
static void set_name(struct process_t *proc, const char *name)
{
    size_t i;

    for (i = 0; i + 1 < PROC_NAME_LEN && name[i] != '\0'; i++) {
        char ch = name[i];
        proc->name[i] = (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
    }
    proc->name[i] = '\0';
}

/// @brief Get the process running now.
/// @return The current process (the idle process when nothing else runs).
struct process_t *current_process(void)
{
    return pc.curr_process;
}

/// @brief Set up a trap frame that enters a fresh program at USER_BASE with
///        an empty stack.
/// @param[out] tf Trap frame to fill.
static void init_user_frame(struct trap_frame_t *tf)
{
    memset(tf, 0, sizeof(struct trap_frame_t));
    tf->cs = USER_CS;
    tf->rip = USER_BASE;
    tf->ss = USER_SS;
    tf->rsp = USER_END;
    tf->rflags = USER_RFLAGS;
}

/// @brief Set up entry to a freshly loaded program.
///
/// Its arguments go on the stack and argc/argv in rdi/rsi, which
/// user/start.asm passes on to main().
/// @param[out] tf Trap frame of the process that will run the program.
/// @param stack_top Where the kernel can reach USER_END right now.
/// @param args Arguments for the program.
static void start_program(struct trap_frame_t *tf, uint8_t *stack_top,
                          const struct exec_args_t *args)
{
    uint64_t argv_va;

    init_user_frame(tf);
    tf->rsp = (int64_t)exec_args_layout(args, stack_top, USER_END, &argv_va);
    tf->rdi = args->argc;
    tf->rsi = (int64_t)argv_va;
}

/// @brief Return a process slot and its memory to the free pools.
/// @param proc Process that is no longer running anywhere.
static void release_process(struct process_t *proc)
{
    if (proc->page_map != 0) {
        free_vm(proc->page_map);
    }
    memset(proc, 0, sizeof(struct process_t));
}

/// @brief Allocate a process with a kernel stack primed to "return" to user
///        mode through trap_return.
///
/// The caller still has to give it a page map.
/// @param parent PID that may wait() for it, or NO_PARENT.
/// @return The new process in state PROC_INIT, or NULL if the table is
///         full.
static struct process_t *alloc_new_process(int parent)
{
    struct process_t *proc = find_unused_process();
    uint64_t stack_top;

    if (proc == NULL) {
        return NULL;
    }

    proc->state = PROC_INIT;
    proc->pid = next_pid++;
    proc->parent = parent;
    proc->stack = (uint64_t)kernel_stacks[proc - process_table];
    memset((void*)proc->stack, 0, KERNEL_STACK_SIZE);
    stack_top = proc->stack + KERNEL_STACK_SIZE; // Top of stack, grows downward.

    // Get base address of trap_frame
    proc->tf = (struct trap_frame_t*)(stack_top - sizeof(struct trap_frame_t));
    init_user_frame(proc->tf);

    // swap() pops SWAP_SAVED_REGS registers and then returns to trap_return.
    proc->context = (uint64_t)proc->tf - (SWAP_SAVED_REGS + 1) * 8;
    *(uint64_t *)(proc->context + SWAP_SAVED_REGS * 8) = (uint64_t) trap_return;

    return proc;
}

/// @brief Make kmain the idle process (PID 0), which runs whenever nothing
///        else is ready.
static void init_idle_process(void)
{
    struct process_t *idle = find_unused_process();

    ASSERT(idle == &process_table[0]);
    idle->pid = IDLE_PID;
    idle->parent = NO_PARENT;
    set_name(idle, "idle");
    idle->state = PROC_RUNNING;
    idle->page_map = P2V(read_cr3());
    idle->stack = BOOT_STACK_TOP - KERNEL_STACK_SIZE;
    pc.curr_process = idle;
}

enum load_result_t {
    LOADED,
    LOAD_BAD_FILE,  // missing, empty, too big or unreadable
    LOAD_NO_MEMORY,
};

/// @brief Build a new page map holding the program at path, with args on
///        its stack, and set tf up to enter it.
///
/// On failure nothing has changed. CR3 is left as it was found.
/// @param path Program file in the root directory.
/// @param args Arguments for the program.
/// @param[out] tf Trap frame to set up for entering the program.
/// @param[out] map The new page map, on success.
/// @return LOADED, LOAD_BAD_FILE or LOAD_NO_MEMORY.
static enum load_result_t load_program(const char *path, const struct exec_args_t *args,
                                       struct trap_frame_t *tf, uint64_t *map)
{
    int64_t size = file_stat_size(path);
    uint64_t caller_map = P2V(read_cr3());
    uint64_t new_map;
    bool loaded;

    if (size <= 0 || size > USER_IMAGE_MAX) {
        return LOAD_BAD_FILE;
    }
    new_map = setup_kvm();
    if (new_map == 0) {
        return LOAD_NO_MEMORY;
    }
    if (!setup_uvm(new_map, (uint64_t)size)) {
        free_vm(new_map);
        return LOAD_NO_MEMORY;
    }

    // Fill the new memory through its own user addresses.
    switch_vm(new_map);
    loaded = file_load(path, (void *)USER_BASE, (uint32_t)size) == size;
    if (loaded) {
        start_program(tf, (uint8_t *)USER_END, args);
    }
    switch_vm(caller_map);

    if (!loaded) {
        free_vm(new_map);
        return LOAD_BAD_FILE;
    }
    *map = new_map;
    return LOADED;
}

/// @brief Load init (PID 1) from the boot disk and make it ready to run.
///
/// Boot cannot go on without it, so a failure says why instead of a bare
/// assertion.
static void init_user_process(void)
{
    struct process_t *proc = alloc_new_process(NO_PARENT);
    struct exec_args_t args;
    bool has_args;

    ASSERT(proc != NULL);
    exec_args_init(&args);
    has_args = exec_args_push(&args, INIT_PATH);
    ASSERT(has_args);

    switch (load_program(INIT_PATH, &args, proc->tf, &proc->page_map)) {
    case LOADED:
        break;
    case LOAD_NO_MEMORY:
        printk("[FATAL] Not enough memory to start %s\n", INIT_PATH);
        ASSERT(0);
    case LOAD_BAD_FILE:
        printk("[FATAL] Cannot load %s from the boot disk\n", INIT_PATH);
        ASSERT(0);
    }
    // Every process inherits these from init through fork.
    file_open_console(proc);
    set_name(proc, INIT_PATH);

    proc->state = PROC_READY;
    append_list_tail(&pc.ready_list, (struct list_t *)proc);
}

/// @brief Create the idle process (the caller) and load init from disk.
void init_process(void)
{
    init_idle_process();
    init_user_process();
}

/// @brief Switch the CPU from prev to current: kernel stack, page map and
///        registers.
///
/// Returns only when prev is scheduled again.
/// @param prev Process running now.
/// @param current Process to run.
static void switch_process(struct process_t *prev, struct process_t *current)
{
    set_tss(current);
    switch_vm(current->page_map);
    // Will change kernel stack for corresponding process.
    // If we are proc1, after swap we are in proc2
    swap(&prev->context, current->context);
}

/// @brief Run the next ready process, or the idle process if none is.
///
/// The caller has already queued the current process wherever it belongs.
static void schedule(void)
{
    struct process_t *prev_proc = pc.curr_process;
    struct process_t *current_proc;

    if (is_list_empty(&pc.ready_list)) {
        // Nothing is ready: fall back to idle (which never sleeps itself).
        ASSERT(prev_proc->pid != IDLE_PID);
        current_proc = &process_table[0];
    } else {
        current_proc = (struct process_t*)remove_list_head(&pc.ready_list);
    }

    current_proc->state = PROC_RUNNING;
    pc.curr_process = current_proc;

    switch_process(prev_proc, current_proc);
}

/// @brief Give the CPU to the next ready process, if there is one.
void yield(void)
{
    struct process_t *process = pc.curr_process;

    // If list is empty there is nothing else to run.
    if (is_list_empty(&pc.ready_list)) {
        return;
    }

    process->state = PROC_READY;
    // Idle is never queued; schedule() picks it when nothing else is ready.
    if (process->pid != IDLE_PID) {
        append_list_tail(&pc.ready_list, (struct list_t *)process);
    }
    schedule();
}


/// @brief Sleep until wake_up() is called for wait.
/// @param wait Wait channel: a WAIT_* value.
void sleep(int wait)
{
    struct process_t *process = pc.curr_process;

    process->state = PROC_SLEEP;
    process->wait = wait;

    append_list_tail(&pc.wait_list, (struct list_t*)process);
    schedule();
}

/// @brief Make every process sleeping on wait ready to run.
/// @param wait Wait channel: a WAIT_* value.
void wake_up(int wait)
{
    struct process_t *process = (struct process_t*)remove_list(&pc.wait_list, wait);

    while (process != NULL) {
        process->state = PROC_READY;
        append_list_tail(&pc.ready_list, (struct list_t*)process);
        process = (struct process_t*)remove_list(&pc.wait_list, wait);
    }
}

/// @brief Free an exited process.
///
/// Only safe once it has switched away for good, i.e. for any process on
/// the kill list other than the current one.
/// @param zombie Process on the kill list.
static void reap(struct process_t *zombie)
{
    struct list_t *node = remove_list(&pc.kill_list, zombie->pid);

    ASSERT(node == (struct list_t *)zombie && zombie->state == PROC_KILLED);
    release_process(zombie);
}

/// @brief Give the children of an exiting process NO_PARENT, since nobody
///        can wait for them any more.
/// @param pid PID of the exiting process.
static void orphan_children(int pid)
{
    for (int i = 0; i < NUM_PROC; i++) {
        if (process_table[i].state != PROC_UNUSED && process_table[i].parent == pid) {
            process_table[i].parent = NO_PARENT;
        }
    }
}

/// @brief Free exited orphans, which have no parent left to wait() for
///        them.
static void reap_orphans(void)
{
    for (int i = 0; i < NUM_PROC; i++) {
        if (process_table[i].state == PROC_KILLED && process_table[i].parent == NO_PARENT) {
            reap(&process_table[i]);
        }
    }
}

/// @brief End the current process. Never returns.
///
/// Its files are closed and its children orphaned; it stays on the kill
/// list until its parent waits for it (or, as an orphan, until it is
/// reaped). init may not exit.
/// @param status Exit status for the parent's wait().
void exit(int status)
{
    struct process_t *process = pc.curr_process;

    if (process->pid == INIT_PID) {
        printk("[FATAL] init exited\n");
        ASSERT(0);
    }

    file_close_all(process);
    orphan_children(process->pid);
    // We are not KILLED yet, so this never frees the stack we run on.
    reap_orphans();
    process->exit_status = status;
    process->state = PROC_KILLED;
    // Reapers find us on the kill list by PID.
    process->wait = process->pid;
    append_list_tail(&pc.kill_list, (struct list_t *)process);

    wake_up(WAIT_EXIT);
    schedule();
}

/// @brief Wait for child process pid to exit and free its resources.
/// @param pid PID of a child of the caller.
/// @param[out] status Receives the child's exit status, unless NULL.
/// @return pid, or -1 if pid is not a child of the caller.
int wait(int pid, int *status)
{
    struct process_t *self = pc.curr_process;

    while (1) {
        struct process_t *child = find_process(pid);

        if (child == NULL || child->parent != self->pid) {
            return -1;
        }
        if (child->state == PROC_KILLED) {
            if (status != NULL) {
                *status = child->exit_status;
            }
            reap(child);
            return pid;
        }
        sleep(WAIT_EXIT);
    }
}

/// @brief Duplicate the current process.
///
/// The child gets a copy of the user memory and shares the open files. It
/// resumes from the same system call with a return value of 0.
/// @return The child's PID, or -1 if there is no free slot or memory.
int fork(void)
{
    struct process_t *parent = pc.curr_process;
    struct process_t *child;

    // Make room: exited orphans are only freed lazily.
    reap_orphans();
    child = alloc_new_process(parent->pid);

    if (child == NULL) {
        return -1;
    }
    child->page_map = setup_kvm();
    if (child->page_map == 0 || !copy_uvm(child->page_map, parent->page_map)) {
        release_process(child);
        return -1;
    }

    file_dup_all(child, parent);
    memcpy(child->name, parent->name, PROC_NAME_LEN);
    memcpy(child->tf, parent->tf, sizeof(struct trap_frame_t));
    child->tf->rax = 0;
    child->state = PROC_READY;
    append_list_tail(&pc.ready_list, (struct list_t *)child);

    return child->pid;
}

/// @brief Replace the current program with the file at path.
///
/// The new program gets fresh memory before the old memory is freed, so on
/// any failure (no such file, too big, unreadable, out of memory) the
/// caller carries on untouched. On success the process starts over at
/// USER_BASE when the system call returns.
/// @param path Program file in the root directory, in kernel memory.
/// @param args Arguments for the program, in kernel memory.
/// @return 0, or -1 on failure.
int exec(const char *path, const struct exec_args_t *args)
{
    struct process_t *process = pc.curr_process;
    uint64_t old_map = process->page_map;
    uint64_t new_map;

    if (load_program(path, args, process->tf, &new_map) != LOADED) {
        return -1;
    }
    process->page_map = new_map;
    switch_vm(new_map);
    free_vm(old_map);
    set_name(process, path);
    return 0;
}

/// @brief Get the letter ps shows for a process state.
/// @param state A PROC_* value.
/// @return 'R' running or ready, 'S' sleeping, 'Z' exited, 'I' starting.
static char state_letter(int state)
{
    switch (state) {
    case PROC_RUNNING:
    case PROC_READY:
        return 'R';
    case PROC_SLEEP:
        return 'S';
    case PROC_KILLED:
        return 'Z';
    default:
        return 'I';
    }
}

/// @brief Fill out with the first process in the table at or after slot
///        cursor.
/// @param cursor Process table slot to start at (0 to begin).
/// @param[out] out The process's PID, parent, state and name.
/// @return The cursor for the next call, or 0 when there are no more.
int process_info(uint32_t cursor, struct procinfo_t *out)
{
    for (uint32_t slot = cursor; slot < NUM_PROC; slot++) {
        struct process_t *proc = &process_table[slot];

        if (proc->state == PROC_UNUSED) {
            continue;
        }
        memset(out, 0, sizeof(*out));
        out->pid = proc->pid;
        out->parent = proc->parent;
        out->state = state_letter(proc->state);
        memcpy(out->name, proc->name, PROC_NAME_LEN);
        return (int)slot + 1;
    }
    return 0;
}
