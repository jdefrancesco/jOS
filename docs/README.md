# jOS internals

These pages explain how jOS works today: a 64-bit x86 kernel that boots
from an ATA disk, runs up to nine user processes, and reads programs and
reads and writes files on a FAT16 partition. They assume you know C and the
basics of x86 (registers, interrupts, paging) but not this code base.

For building, running and the list of system calls at a glance, start with
the [project README](../README.md).

## Contents

Read them in this order the first time; each page links to the source files
it describes.

| Page | What it covers |
| ---- | -------------- |
| [Boot](boot.md) | Power-on to `kmain`: the MBR, the stage 2 loader, long mode, loading the kernel |
| [Memory](memory.md) | 4 KiB frames, page tables, the shared kernel map, a process's address space and what it costs |
| [Processes](processes.md) | The process table, scheduling, `fork`/`exec`/`exit`/`wait`, exit statuses |
| [System calls](syscalls.md) | The `int 0x80` interface, every call, and how to add one |
| [Storage](storage.md) | The disk image, the ATA PIO driver, the FAT16 reader and file descriptors |
| [Power off](power.md) | How `shutdown` finds the ACPI tables and turns the machine off |
| [User space](userspace.md) | How programs are built and started, the C library, the shell |
| [Testing](testing.md) | Unit, image and QEMU tests, and how to debug a failure |

## The system in one picture

```
power on
  │
  ▼
BIOS ─► MBR (LBA 0) ─► stage 2 loader (LBA 1-62)
                         real mode ─► protected mode ─► long mode
                         C stage: ATA + FAT16 read KERNEL.BIN to 0x200000
                         │
                         ▼
kernel at 0xffff800000200000
  kmain: IDT ─► physical memory ─► kernel page tables ─► system calls
         ─► FAT16 on the ATA disk ─► processes
  │
  ├─ pid 0  idle   kmain's own context; halts until the next interrupt
  └─ pid 1  init ──fork+exec──► pid 2  sh ──fork+exec──► ls, cat, echo, ps, ...
```

## Numbers worth remembering

| What | Value | Defined in |
| ---- | ----- | ---------- |
| Page size | 4 KiB; the kernel maps RAM with 2 MiB pages | `PAGE_SIZE`, [memory.h](../memory.h) |
| Kernel virtual base | `0xffff800000000000`, mapped to physical 0 | `KERN_BASE`, [memory.h](../memory.h) |
| Physical memory used | first 1 GiB only | `MAX_ADDR`, [memory.h](../memory.h) |
| Kernel load address | physical `0x200000` | `KERNEL_LOAD_ADDR`, [bootinfo.h](../bootinfo.h) |
| User memory | image from `0x400000`, 64 KiB stack below `0x600000` | `USER_BASE`, [memory.h](../memory.h) |
| Largest program | 1980 KiB | `USER_IMAGE_MAX`, [memory.h](../memory.h) |
| Kernel stack | 16 KiB per process | `KERNEL_STACK_SIZE`, [process.h](../process.h) |
| Process slots | 10, including idle | `NUM_PROC`, [process.h](../process.h) |
| Timer | 100 Hz, so one tick is 10 ms | `init_pit`, [kernel.asm](../kernel.asm) |
| Open files | 16 per process, 64 system-wide | `MAX_FDS`, [file.h](../file.h); `MAX_OPEN_FILES`, [file.c](../file.c) |
| Disk image | 16128 sectors (8064 KiB); FAT16 from LBA 63 | `DISK_CYLINDERS`, [Makefile](../Makefile) |

## Current limits

- **Simple files.** Programs can create, write, read and remove files, but
  only in the root directory, with FAT 8.3 names and no timestamps. An open
  file cannot be removed, and nothing can be written past the end of a file.
- **Fixed process memory.** A process gets its program image and a 64 KiB
  stack, both mapped when it starts. There is no heap to grow, and the
  stack does not grow either. See [memory](memory.md#what-a-process-costs).
- **One CPU, no kernel preemption.** Kernel code runs with interrupts off;
  only user code and the idle loop are interrupted.
- **Polled ATA only.** Only the primary master is supported, through PIO and
  LBA28, with no DMA and no drive interrupts.

The [project README](../README.md#todo) keeps the TODO list.
