# jOS - My tiny, useless, OS!

`jOS` is a small, "Unixy" 64bit Intel OS I am developing for fun and
entertainment. This is what you end up doing when you have no life for
the most part...

Don't end up like me kids...

![ss-jOS](screenshots/ss-jOS.png)

How it all works, from the boot sector to the shell, is explained in
[docs/](docs/README.md).

## Building and running

You need `nasm`, an `x86_64-elf` cross toolchain (gcc, ld, objcopy, ar),
`python3`, and `qemu-system-x86_64` and/or `bochs`. On macOS:
`brew install nasm x86_64-elf-gcc qemu bochs`.

```sh
make            # build build/jos.img
make run        # boot it in QEMU (console also mirrored to this terminal)
make bochs      # boot it in Bochs
make test       # host unit tests + QEMU end-to-end tests
make coverage   # coverage of the host-tested kernel code
```

The boot page tables use 1 GiB pages, so QEMU needs `-cpu qemu64,+pdpe1gb`
(the Makefile passes it). Without it the loader says so and stops.

At the `[jsh ]$` prompt, type the name of any program on the disk followed
by its arguments (`ls`, `ps`, `echo hi there`, `cat motd.txt`, `clear`, ...),
`help`, or `exit` (init starts a fresh shell). `shutdown` powers the machine
off, which also closes QEMU or Bochs. `$?` expands to the exit status of the
last command: what its `main` returned, 127 if it was not found, or 128 plus
the CPU exception number if it crashed. `echo hi > a.txt` writes a file on
the disk (`> FILE` replaces what it held) and `rm a.txt` removes it; files
written this way are still there after a reboot. `proctest`, `filetest` and
`memtest` are small checks used by the end-to-end tests.

## How it boots

1. `boot/boot.asm` (MBR) loads the stage 2 loader from LBA 1-62.
2. `boot/loader/loader.asm` checks the CPU, saves the E820 memory map in the
   boot info block at `0x20000`, enables A20, and switches to long mode.
3. The loader's C stage (`boot/loader/main.c`) reads `KERNEL.BIN` from the
   FAT16 partition with the ATA PIO driver (`ata.c`) and copies it to
   `0x200000`.
4. The kernel sets up interrupts, paging, system calls, mounts the FAT16
   partition on the ATA disk (`file.c` on top of `fat16.c` and `ata.c`),
   becomes the idle process (pid 0), and loads `INIT` from the disk as pid 1.
5. `init` forks and execs `sh`, restarting it whenever it exits.

`tools/mkimg.py` builds the disk image directly (MBR, loader, and a FAT16
partition holding the kernel, every program in `user/` and the files in
`rootfs/`), so there is no need to mount anything or use FreeDOS.

## Layout

| Path | What |
|------|------|
| `boot/` | MBR, stage 2 loader and its C stage |
| `docs/` | how jOS works: boot, memory, processes, system calls, storage, user space, testing |
| `*.c`, `*.asm` (top level) | the kernel |
| `ata.c` | polled ATA PIO driver (primary master, LBA28), shared by loader and kernel |
| `fat16.c` | FAT16 mounting and reading over a sector-read callback, shared by loader, kernel and tests |
| `fat16_write.c` | creating, writing and removing FAT16 files (kernel and tests) |
| `file.c` | file descriptors: the console and disk files |
| `memory.c` | the 4 KiB frame allocator and the kernel's mapping of RAM |
| `vm.c` | page tables and user address spaces (kernel and tests) |
| `exec_args.c` | lays out `argc`/`argv` on a new program's stack |
| `lib/` | user-space C library and system call stubs |
| `user/<name>/main.c` | user programs; each lands on the disk as `NAME` |
| `rootfs/` | plain files copied to the root of the disk (e.g. `MOTD.TXT`) |
| `tools/mkimg.py` | disk image builder |
| `tests/` | `test_fat16.c`, `test_fat16_write.c`, `test_exec_args.c`, `test_ata.c` (against a simulated drive), `test_vm.c` (host); `test_mkimg.py`, `test_e2e.py` (QEMU) |

To add a program, create `user/<name>/main.c` and append `<name>` to
`USER_PROGS` in the Makefile (names must fit FAT 8.3, e.g. `totalmem`).
Programs start at `main(int argc, char *argv[])` with `argv[0]` set to the
name they were run as; `exec` accepts up to 16 arguments and 256 bytes of
argument text.

## System calls

`int 0x80` with `rax` = number, `rdi` = argument count, `rsi` = pointer to
the arguments. Pointers must lie in the caller's mapped user memory.

| # | Call | # | Call |
| --- | ---- | --- | ---- |
| 0 | write(fd, buf, len) | 10 | fork() |
| 1 | sleep(ticks) | 11 | exec(path, argv) |
| 2 | exit(status) | 12 | readdir(cursor, dirent) |
| 3 | wait(pid, status) | 13 | getpid() |
| 4 | keyboard_read() | 14 | procinfo(cursor, info) |
| 5 | total_memory() | 15 | create(path) |
| 6 | open(path) | 16 | remove(path) |
| 7 | read(fd, buf, len) | 17 | free_memory() |
| 8 | fsize(fd) | 18 | shutdown() |
| 9 | close(fd) |  |  |

Arguments, return values and how to add a call: [docs/syscalls.md](docs/syscalls.md).

## TODO

Nearly everything...
