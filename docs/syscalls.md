# System calls

User programs talk to the kernel through one software interrupt, `int 0x80`.
The kernel side is [syscall.c](../syscall.c) and [syscall.h](../syscall.h);
the user side is [lib/syscall.asm](../lib/syscall.asm) and
[lib/lib.h](../lib/lib.h).

## Calling convention

| Register | On entry | On return |
| -------- | -------- | --------- |
| `rax` | system call number | result |
| `rdi` | number of arguments | |
| `rsi` | pointer to an array of 64-bit arguments | |

The stubs in `lib/syscall.asm` receive their arguments in the normal SysV
registers. Each copies them into a small array on its own stack, points
`rsi` at it, and executes `int 0x80`:

```nasm
; syscall2 NR: arguments in rdi, rsi
sub rsp, 16
mov eax, NR
mov [rsp], rdi
mov [rsp+8], rsi
mov rdi, 2          ; argument count
mov rsi, rsp        ; argument array
int 0x80
add rsp, 16
ret
```

Vector `0x80` is the only IDT gate with DPL 3, so it is the only one user
code may raise with `int`. Like every gate it clears `IF`, so a system call
runs to completion, or to a `sleep()`, without being preempted.

Failure is signalled by -1 (or another negative value) in `rax`. There is
no `errno`; the console shows extra detail for some errors, such as disk
failures.

## Validation

User space is untrusted, so the checks happen in layers before any handler
touches user memory:

1. **`system_call()`** rejects an unknown number, a wrong argument count (it
   must equal the count registered for that call), and an argument array
   that is not in the caller's memory.
2. **Each handler** checks every pointer it uses with
   `is_user_range(addr, size)`. That asks `is_user_mapped()` in
   [vm.c](../vm.c) whether every page of the range is mapped user memory in
   the caller's page tables. A range inside `[USER_BASE, USER_END)` can
   still fail: the gap between the program and its stack is not mapped
   (see [memory](memory.md#user-address-space)).
3. **Strings** are copied into kernel buffers with `copy_user_string()`,
   which checks every byte and needs a NUL within the limit: 64 bytes for
   paths, 256 for `exec` arguments.
4. **Narrow arguments** (`int`, `uint32_t`) arrive in 64-bit slots whose top
   half is undefined, so handlers cast to the declared type before using
   them.

The kernel reads and writes user memory directly. During a system call
`CR3` still holds the caller's page tables, so user addresses mean what the
caller meant, and a range that passed the check cannot fault.

## The calls

| # | C wrapper (`lib.h`) | Returns | Notes |
| - | ------------------- | ------- | ----- |
| 0 | `int64_t writeu(int fd, const void *buf, uint32_t size)` | `size`, or -1 | Writes at the position and moves it on; a file grows as needed, all or nothing. The console (fds 0-2 at start) prints in yellow and copies to debug port `0xe9`; a form feed clears the screen |
| 1 | `void sleepu(uint64_t ticks)` | | Sleeps at least `ticks` timer ticks (10 ms each) |
| 2 | `void exitu(int status)` | never | Ends the process; `status` goes to the parent's `waitu` |
| 3 | `int waitu(int pid, int *status)` | `pid`, or -1 | Waits for a child to exit and reaps it. `status` may be NULL. -1 if `pid` is not a child or `status` is a bad pointer |
| 4 | `unsigned char keyboard_readu(void)` | a character | Blocks until a key is pressed (US layout) |
| 5 | `int get_total_memoryu(void)` | MiB | Usable RAM from the E820 map |
| 6 | `int openu(const char *path)` | fd, or -1 | Opens a file in the root directory for reading and writing. `path` is 8.3 in any case |
| 7 | `int64_t readu(int fd, void *buf, uint32_t size)` | bytes read, 0 at end of file, or -1 | Advances the shared position. Fails on the console |
| 8 | `int64_t fsizeu(int fd)` | size, or -1 | -1 for the console |
| 9 | `int closeu(int fd)` | 0, or -1 | |
| 10 | `int forku(void)` | child PID in the parent, 0 in the child, or -1 | |
| 11 | `int execu(const char *path, char *const argv[])` | never on success; -1 | `argv` is NULL-terminated, up to 16 entries and 256 bytes of strings. `argv` itself may be NULL |
| 12 | `int readdiru(int cursor, struct dirent_t *entry)` | next cursor, 0 at the end, or -1 on a disk error | Start at cursor 0; lists files and directories in the root |
| 13 | `int getpidu(void)` | PID | |
| 14 | `int procinfou(int cursor, struct procinfo_t *info)` | next cursor, or 0 at the end | Pages through the process table like `readdiru` |
| 15 | `int createu(const char *path)` | fd, or -1 | Creates the file, or empties it if it exists, and opens it. -1 for a bad name, a full disk or root directory, or no free fd |
| 16 | `int removeu(const char *path)` | 0, or -1 | Removes the file. -1 if it is missing or any process has it open |
| 17 | `int64_t freememu(void)` | bytes | Memory the kernel can still hand out, in whole 4 KiB frames. The tests use it to check for leaks |
| 18 | `int shutdownu(void)` | never on success; -1 | Powers the machine off through ACPI. -1 if the firmware's tables cannot be read, or if the machine is still running a second after being asked to stop. See [power off](power.md) |

[Processes](processes.md#the-process-life-cycle) has the details of `fork`,
`exec`, `exit` and `wait`, and [storage](storage.md#file-descriptors) has the
details of the file calls.

### Shared structures

These are defined twice, once for the kernel and once in `lib/lib.h` for user
programs. The two copies must match:

```c
struct dirent_t {          // file.h and lib.h
    uint32_t size;
    uint32_t attributes;   // FAT attribute byte; 0x10 = directory
    char name[16];         // "NAME.EXT", NUL-terminated
};

struct procinfo_t {        // process.h and lib.h
    int32_t pid;
    int32_t parent;        // NO_PARENT (-1) if none
    char state;            // 'R', 'S', 'Z' or 'I'
    char name[16];
};
```

The `exec` limits are also defined twice: `EXEC_MAX_ARGS` and
`EXEC_ARG_BYTES` in [exec_args.h](../exec_args.h), and `MAX_ARGS` and
`MAX_ARG_BYTES` in `lib/lib.h`.

## Adding a system call

1. **Number:** add `SYS_NAME = n` to `enum syscall_nr_t` in `syscall.h`,
   before `SYS_COUNT`.
2. **Handler:** write `static int64_t sys_name(int64_t *argptr)` in
   `syscall.c`. Validate every pointer with `is_user_range()`, copy strings
   with `copy_user_string()`, and cast narrow arguments.
3. **Register:** call `register_call(SYS_NAME, sys_name, arg_count)` in
   `init_system_call()`. The count must match what the stub passes.
4. **Stub:** add `%define SYS_NAME n` and `global name` in
   `lib/syscall.asm`, and a stub line such as `nameu: syscall2 SYS_NAME`.
   The stubs exist for up to three arguments.
5. **Prototype:** declare the wrapper in `lib/lib.h` and say what it
   returns.
6. **Test:** exercise the call from a user program (`user/proctest` collects
   the process ones) and add an end-to-end test in
   [tests/test_e2e.py](../tests/test_e2e.py). Include a bad pointer and a
   bad argument where they apply.
7. **Document:** add a row to the table above and to the README.
