# Processes

The code is in [process.c](../process.c) and [process.h](../process.h), with
the interrupt path in [trap.c](../trap.c) and
[trap_asm.asm](../trap_asm.asm).

## The process table

There is a fixed table of `NUM_PROC` (10) `struct process_t` slots. The main
fields:

| Field | Meaning |
| ----- | ------- |
| `next` | Link for whichever list the process is on; it must stay the first field |
| `pid` | Process ID. Idle is 0, init is 1, and later PIDs count up and are never reused |
| `state` | One of the states below |
| `name` | What it was run as, lower-cased, up to 15 characters (shown by `ps`) |
| `parent` | PID that may `wait()` for it, or `NO_PARENT` (-1) |
| `exit_status` | Set by `exit()`, collected by the parent's `wait()` |
| `wait` | Wait channel while sleeping; its own PID once on the kill list |
| `stack` | Kernel stack: 16 KiB, fixed to the process slot |
| `tf` | Trap frame at the top of the kernel stack |
| `context` | Saved kernel stack pointer for `swap()` |
| `page_map` | PML4, kernel virtual address |
| `files[16]` | Open file descriptors (see [storage](storage.md#file-descriptors)) |

### States

| State | `ps` | Meaning |
| ----- | ---- | ------- |
| `PROC_UNUSED` | | Free slot |
| `PROC_INIT` | `I` | Being created |
| `PROC_RUNNING` | `R` | On the CPU |
| `PROC_READY` | `R` | On the ready list |
| `PROC_SLEEP` | `S` | On the wait list |
| `PROC_KILLED` | `Z` | Exited; on the kill list until reaped |

Three lists hang off `struct process_control_t`: **ready** (FIFO, the run
queue), **wait** (sleeping processes) and **kill** (exited processes not yet
freed).

## The first two processes

`init_process()` runs at the end of boot:

- **Idle (pid 0)** is slot 0 and simply *is* `kmain`. It keeps the boot stack
  and the kernel page tables. When `kmain` returns, it falls into
  `idle_loop` (`sti; hlt`). Idle is never put on the ready list; the
  scheduler picks it only when nothing else is ready.
- **Init (pid 1)** is created with `alloc_new_process()`. The kernel loads
  the file `INIT` into a new address space the same way `exec` does, with
  `argv = { "INIT" }`. Then it opens the console on descriptors 0, 1 and 2
  and queues init as ready. The first timer interrupt switches to it.

[user/init/main.c](../user/init/main.c) loops forever: it forks, execs `sh`
in the child, and waits for it, so the shell is restarted whenever it exits.
If `fork` fails it retries after 100 ticks. Init must never exit; if it
does, the kernel stops with `[FATAL] init exited`.

## Kernel stacks and trap frames

Every process except idle has its own 16 KiB kernel stack, one per process
slot, in the kernel's `.bss` (see [memory](memory.md#kernel-stacks)).
`set_tss()` points
`TSS.rsp0` at the top of the current process's stack, so when an interrupt
or system call arrives in user mode, the CPU switches to that stack and
pushes `ss`, `rsp`, `rflags`, `cs` and `rip`.

Each IDT vector stub in `trap_asm.asm` then pushes an error code (0 if the
CPU did not push one) and the vector number, and jumps to `trap`. `trap`
pushes the 15 general registers. The stack now holds a complete
`struct trap_frame_t` (see [trap.h](../trap.h)), and `trap` calls
`handler(tf)`. On the way out, `trap_return` pops the registers, drops the
vector and error code, and `iretq`s.

The handler can change the frame: system calls put their result in
`tf->rax`, and `exec` rewrites `rip`, `rsp`, `rdi` and `rsi` so the
`iretq` enters the new program.

All IDT entries are interrupt gates, so the CPU clears `IF` on entry.
**Kernel code always runs with interrupts off**, apart from the idle loop.
A process can lose the CPU only while it is in user mode (to the timer), or
by sleeping or exiting inside the kernel.

## Context switching

`swap(&prev->context, next->context)` in `trap_asm.asm` is the whole
switch. It pushes the callee-saved registers (`rbx`, `rbp`, `r12`-`r15`),
stores `rsp` in `prev->context`, loads `next->context` into `rsp`, pops the
same registers, and returns on the new stack. Before calling it,
`switch_process()` sets `TSS.rsp0` and loads the new process's `CR3`.

A process that has never run has no real context yet, so
`alloc_new_process()` fakes one. Below its trap frame it leaves six zeroed
register slots and a return address of `trap_return`. Its first `swap()`
"returns" into `trap_return`, which `iretq`s to user mode using the trap
frame:

| Register | Value |
| -------- | ----- |
| `cs` | `0x13` (user code) |
| `ss` | `0x1b` (user data) |
| `rip` | `USER_BASE` |
| `rsp` | Below the arguments |
| `rflags` | `0x202` (interrupts on) |

## Scheduling

The scheduler is round robin, driven by the 100 Hz timer:

1. IRQ 0 arrives (vector 32). `timer_handler()` increments `ticks` and wakes
   everything sleeping on `WAIT_TIMER`.
2. `handler()` sends EOI and calls `yield()`.
3. `yield()` returns at once if the ready list is empty. Otherwise it puts
   the current process at the tail (idle excepted) and calls `schedule()`.
4. `schedule()` takes the head of the ready list, or idle if the list is
   empty, marks it running, and calls `switch_process()`.

### Sleeping and waking

```c
void sleep(int channel);   // current process -> wait list, then schedule()
void wake_up(int channel); // every sleeper on channel -> ready list
```

| Channel | Who sleeps on it | Who wakes it |
| ------- | ---------------- | ------------ |
| `WAIT_TIMER` (-1) | `sleepu()` (`sys_sleep`) | every timer tick |
| `WAIT_KEYBOARD` (-2) | `keyboard_readu()` when the key buffer is empty | the keyboard interrupt |
| `WAIT_EXIT` (-3) | a parent in `wait()` | any `exit()` |

Wake-ups are broadcast, so a woken process must check its condition again:
`sys_sleep` loops until enough ticks have passed, and `wait()` scans for its
child again.

## The process life cycle

### `fork()`

1. Reap exited orphans to free their slots (see below).
2. `alloc_new_process()` claims a slot and its kernel stack.
3. `setup_kvm()` makes the child's page map, and `copy_uvm()` gives it a
   copy of each page the parent has: its image and its stack.
4. `file_dup_all()` shares the open files, so parent and child share
   positions, as on UNIX. This is how every process gets the console on
   descriptors 0-2: the kernel gives them to `INIT`, and everything else
   descends from it.
5. The child gets the parent's name and a copy of its trap frame with
   `rax = 0`. It is queued as ready, and the parent gets the child's PID.

`fork` returns -1, with nothing leaked, if there is no free slot or not
enough memory.

### `exec(path, argv)`

`sys_exec` first copies the path (at most 63 characters) and the arguments
(at most 16, 256 bytes in all) into kernel memory, because `exec` is about
to replace the caller's memory. Then `exec()` calls `load_program()`, which:

1. Looks up the file, which must be non-empty and at most `USER_IMAGE_MAX`.
2. Builds a new page map with `setup_kvm()` and `setup_uvm()`: zeroed pages
   for the file and a 64 KiB stack.
3. Switches `CR3` to the new map and reads the file to `USER_BASE`.
4. Lays out the argument strings and a NULL-terminated `argv` array at the
   top of the new stack, with [exec_args.c](../exec_args.c). It sets
   `rdi = argc` and `rsi = argv` and resets `rip` and `rsp`. `rsp` is left
   16-byte aligned for the call into `main`.
5. Switches `CR3` back.

Only then does `exec()` make the new map the process's own, switch to it
and free the old one. It also renames the process; open files stay open.

If any step fails (no such file, too big, a read error, out of memory),
the new map is freed and `exec` returns -1. The caller still has all of
its memory and carries on.

### `exit(status)`

1. Close all its files.
2. Orphan its children: their `parent` becomes `NO_PARENT`.
3. Reap any exited orphans.
4. Record the status, become `PROC_KILLED`, and join the kill list.
5. Wake `WAIT_EXIT` sleepers and schedule away for good.

The process cannot free its page map while running on it, so its memory
is freed later by whoever reaps it.

### `wait(pid, &status)`

Waits for one specific child. It returns -1 straight away if `pid` is not a
child of the caller. Otherwise it sleeps on `WAIT_EXIT` until the child is
`PROC_KILLED`, copies out the exit status, reaps the child (freeing its
memory and its slot), and returns `pid`. There is no
"wait for any child".

### Orphans

A child whose parent exits first can never be waited for. Once it exits it
stays on the kill list until the next `exit()` or `fork()` in any process
calls `reap_orphans()`. Reaping is lazy but bounded: slots never leak.

## Exit statuses

| Status | Set by | Meaning |
| ------ | ------ | ------- |
| 0 / 1 | the program | `EXIT_SUCCESS` / `EXIT_FAILURE`; `main`'s return value becomes the status |
| 126 | shell | `exec` failed |
| 127 | shell | Command not found |
| 128 + n | kernel | Killed by CPU exception n, like a fatal signal: 142 is a page fault (14), 141 a general protection fault (13) |

A user-mode exception prints `[Usermode] TrapNo: n` and the faulting
`RIP`, then calls `exit(128 + n)`. An exception in kernel mode is a kernel
bug. It prints `[PANIC] Kernel trap ...` with the vector, error code, `RIP`
and `CR2`, and halts.

## Limits

- **Ten slots in all.** Idle takes one, so at most nine user processes. A
  small program costs 84 KiB, so slots run out before RAM unless the
  machine has only a few MiB (see [memory](memory.md#what-a-process-costs)).
- **No signals and no `kill`.** A process ends only by `exit` or by a CPU
  exception.
- **No priorities and no blocking I/O other than the keyboard.** Disk reads
  are polled with interrupts off, so a long read stalls the whole system
  until it finishes.
