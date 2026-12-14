# User space

## How a program is built

Each program is one C file, `user/<name>/main.c`. The Makefile turns it into
a flat binary:

1. Compile `main.c` with the kernel's freestanding flags plus `-Ilib`.
2. Link it with `user/start.o` first, then `libjos.a`, using
   [user/link.lds](../user/link.lds), which places everything at `0x400000`
   (`USER_BASE`).
3. `objcopy -O binary`: the file holds the bytes from `0x400000` up, with
   no headers. `.bss` is not stored; `exec` zeroes the whole user page
   instead.
4. `mkimg.py` stores it on the disk under its name in upper case.

There is no executable format to parse. `exec` copies the file to
`0x400000` and jumps to its first byte, which is `start` in
[user/start.asm](../user/start.asm):

```nasm
start:
    call main        ; rdi = argc, rsi = argv, set by exec
    mov edi, eax
    call exitu       ; main's return value is the exit status
```

`exec` leaves `rsp` 16-byte aligned below the arguments, as the SysV ABI
expects at a `call` (see
[processes](processes.md#execpath-argv)).

## The C library

`libjos.a` is built from [lib/](../lib/). Programs include `lib.h`:

| Piece | Provides |
| ----- | -------- |
| [lib/syscall.asm](../lib/syscall.asm) | A stub for every system call (`writeu`, `readu`, `forku`, ...); see [system calls](syscalls.md) |
| [lib/print.c](../lib/print.c) | `printf` with `%d %u %x %s` |
| [lib/lib.asm](../lib/lib.asm) | `memset`, `memcpy`, `memmove`, `memcmp` |
| [lib/string.c](../lib/string.c) | `strlen`, `strcmp` |

`printf` reads every integer argument as 64-bit, so cast `int` values when
passing them:

```c
printf("%d file(s)\n", (int64_t)count);
```

There is no heap (`malloc`), no `stdin`/`stdout` and no `errno`. Output is
`writeu` to the screen; input is `keyboard_readu`, one character at a time.

## The programs

| Program | What it does |
| ------- | ------------ |
| [init](../user/init/main.c) | pid 1: starts `sh`, waits for it, and starts it again whenever it exits |
| [sh](../user/sh/main.c) | The shell (below) |
| [ls](../user/ls/main.c) | Lists the root directory with sizes; `<DIR>` for directories |
| [cat](../user/cat/main.c) | Prints each file named; reports missing files and carries on; status 1 if any failed |
| [echo](../user/echo/main.c) | Prints its arguments separated by single spaces |
| [ps](../user/ps/main.c) | Lists processes: PID, parent PID, state letter, name |
| [totalmem](../user/totalmem/main.c) | Prints usable RAM in MiB |
| [proctest](../user/proctest/main.c) | Exercises `fork`, `exec` limits, `wait` and exit statuses for the end-to-end tests; `proctest fault` reports a child killed by a page fault |

## The shell

[user/sh/main.c](../user/sh/main.c) prints `[jsh ]$ `, reads a line, and
runs it.

- **Line editing** is limited to backspace, and lines hold up to 80
  characters.
- **Words** are separated by spaces. There is no quoting, redirection,
  pipes or globbing yet.
- **More than 16 words** fails with
  `[ERROR] too many arguments (max 16)`.
- **Built-ins:** `help`, and `exit`, which ends the shell (`init` then
  starts a new one).
- **`$?`**, as a whole word, is replaced by the exit status of the last
  command: `echo $?`.

Anything else is a program on the disk. The shell first checks the file
opens, then forks; the child `execu`s the program with the whole word list
as `argv`, and the shell waits for it. Names are not case sensitive, so
`LS` and `ls` both work.

| Status of the last command | When |
| -------------------------- | ---- |
| the program's exit status | it ran |
| 127 | no such file: `[ERROR] name: command not found` |
| 126 | `exec` failed: `[ERROR] name: cannot execute` |
| 1 | `fork` failed or too many arguments |
| 128 + n | the program died of CPU exception n |

When the shell exits it returns the last status, so a parent sees the same
value as `$?`.

## Adding a program

1. Create `user/<name>/main.c` with `int main(int argc, char *argv[])` and
   `#include "lib.h"`.
2. Append `<name>` to `USER_PROGS` in the [Makefile](../Makefile). The name
   must fit FAT 8.3: at most 8 characters from `A-Z 0-9 _ -`.
3. Run `make`, then `make run`, and type the name at the prompt.
4. Add an end-to-end test in [tests/test_e2e.py](../tests/test_e2e.py), and
   add the name to `DISK_FILES` there; the `ls` test checks every file on
   the disk.

The whole program, with its data and stack, has to fit in the 2 MiB user
page; the image itself may be at most 1984 KiB.

## Adding a plain file

Put it directly in [rootfs/](../rootfs/). Every regular file there is copied
to the root of the disk under its own name (8.3, upper-cased on disk);
subdirectories and dotfiles are skipped. `.gitignore` ignores `*.txt`
elsewhere in the repository, but `rootfs/*.txt` is tracked.
