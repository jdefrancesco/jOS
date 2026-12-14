# Boot

This page follows the machine from the BIOS handing over control to the
kernel's `kmain` returning into the idle loop. Three programs take part:

| Stage | Source | Runs at | Mode |
| ----- | ------ | ------- | ---- |
| MBR | [boot/boot.asm](../boot/boot.asm) | `0x7c00` | 16-bit real mode |
| Stage 2 loader | [boot/loader/loader.asm](../boot/loader/loader.asm) | `0x7e00` | real, then protected, then long mode |
| Loader C stage | [boot/loader/entry.asm](../boot/loader/entry.asm), [boot/loader/main.c](../boot/loader/main.c) | `0xffff800000100000` (physical 1 MiB) | 64-bit |
| Kernel | [kernel.asm](../kernel.asm), [main.c](../main.c) | `0xffff800000200000` (physical 2 MiB) | 64-bit |

The disk layout these stages rely on is described in
[storage](storage.md#disk-layout): the MBR is at LBA 0, the loader fills
LBA 1-62, and the FAT16 partition with `KERNEL.BIN` starts at LBA 63.

## Physical memory during boot

```
0x200000 ┬ kernel (KERNEL.BIN, read by the loader's C stage)
         │ ▲ loader C stage stack, grows down from 0x200000
0x100000 ┼ loader C stage (copied here from the end of the loader)
         │ ...
0x073fff ┤ boot page tables, 0x70000-0x73fff
0x070000 ┤
         │ ...
0x020000 ┼ boot info block: the E820 memory map (bootinfo.h)
         │ ...
0x007e00 ┼ stage 2 loader (62 sectors)
0x007c00 ┼ MBR; real-mode stack grows down from here
0x000000 ┴ BIOS data and interrupt vectors
```

The constants are shared between assembly and C:
[boot/boot.inc](../boot/boot.inc) for the assembly side and
[bootinfo.h](../bootinfo.h) for the C side. Keep them in sync.

## 1. MBR

The BIOS loads sector 0 to `0x7c00` and jumps to it with the boot drive in
`dl`. `boot.asm`:

1. Sets up segments and a stack below `0x7c00`.
2. Checks for the BIOS extended disk services (`int 0x13`, `ah=0x41`).
3. Reads `STAGE2_SECTORS` (62) sectors from LBA 1 to `0x7e00` with an
   extended read (`ah=0x42`).
4. Jumps to `0x7e00`, still with the drive number in `dl`.

If either BIOS call fails it prints `We have error in boot process.` and
halts. The partition table in the MBR is left empty in the source;
[tools/mkimg.py](../tools/mkimg.py) fills it in when it builds the image.

## 2. Stage 2 loader, real mode

`loader.asm` does the checks that are easiest with the BIOS still available:

- **`check_cpu`** uses CPUID leaf `0x80000001` to require long mode
  (EDX bit 29) and 1 GiB pages (EDX bit 26). The boot page tables use 1 GiB
  pages, which is why QEMU needs `-cpu qemu64,+pdpe1gb`.
- **`get_memory_map`** calls E820 (`int 0x15`, `eax=0xe820`) repeatedly and
  stores the entries in the boot info block at `0x20000`: a 32-bit count,
  4 bytes of padding, then up to 50 entries of 20 bytes (`struct e820_t`).
  The kernel reads this later to find usable RAM.
- **`check_a20`** writes to `0x7c00` and checks whether the write shows up
  at `0xffff:0x7c10` (physical `0x107c00`). If it does, the address line is
  off, and the loader enables it through the fast A20 port `0x92`.
- It switches the screen to 80x25 text mode (`int 0x10`, mode 3).

Each check prints a message and halts on failure (see
[failure messages](#failure-messages)).

## 3. Protected mode, then long mode

`enter_protected_mode` loads a flat 32-bit GDT and an empty IDT with
interrupts off, sets `CR0.PE`, and far-jumps to 32-bit code.

`pm_entry` then builds the **boot page tables** at `0x70000`:

| Table | Address | Entry |
| ----- | ------- | ----- |
| PML4 | `0x70000` | [0] → `0x71000`, [256] → `0x72000` |
| PDPT for low memory | `0x71000` | [0] = 1 GiB page at physical 0 |
| PDPT for the kernel half | `0x72000` | [0] = 1 GiB page at physical 0 |

So the first gigabyte of physical memory appears twice: at address 0
(identity, so the loader keeps running once paging is on) and at
`0xffff800000000000`, where the C stage and the kernel are linked. The
kernel replaces these tables with its own soon after it starts (see
[memory](memory.md#kernel-address-space)).

It then enables long mode in the usual order:

1. Load a 64-bit GDT.
2. Set `CR4.PAE`.
3. Point `CR3` at the PML4.
4. Set `EFER.LME` (MSR `0xc0000080`, bit 8).
5. Set `CR0.PG`.
6. Far-jump to 64-bit code.

In long mode, `lm_entry` copies the C stage to physical `0x100000` and jumps
to it at its linked address `0xffff800000100000`. The C stage is appended to
the assembled loader, after the `c_stage` label; the Makefile concatenates
`stage2.bin` and `loader_c.bin` into `loader.bin`. Together they must fit in
the 62 sectors before the partition, and `mkimg.py` refuses an image where
they don't.

## 4. Loader C stage

[entry.asm](../boot/loader/entry.asm) sets the stack to
`0xffff800000200000`, just below where the kernel will go, clears `.bss`
(`objcopy -O binary` drops it), and calls `loader_main` in
[main.c](../boot/loader/main.c). `loader_main`:

1. `ata_init()`: detects the primary ATA master and gets its size.
2. `fat16_mount()`: finds partition 0 in the MBR and validates the FAT16
   boot sector.
3. `fat16_find("KERNEL.BIN")`: looks the file up in the root directory.
4. Checks the size is between 1 byte and `KERNEL_MAX_SIZE` (1 MiB).
5. `fat16_read()`: reads the whole file to physical `0x200000`.

When `loader_main` returns, `entry.asm` jumps to `0xffff800000200000`, the
first byte of the kernel image.

The C stage links the kernel's own `ata.o`, `fat16.o`, `print.o` and
`klib_asm.o`, so the loader and kernel share one ATA driver and one FAT16
reader. See [storage](storage.md).

## 5. Kernel entry

[kernel.asm](../kernel.asm) is linked first, so `start` is the first byte of
`KERNEL.BIN`. It:

- **Loads the kernel GDT.** The selectors are used throughout the kernel:

  | Selector | Segment |
  | -------- | ------- |
  | `0x00` | null |
  | `0x08` | kernel code (ring 0) |
  | `0x10` | user code (DPL 3); user `cs` is `0x13` |
  | `0x18` | user data (DPL 3); user `ss` is `0x1b` |
  | `0x20` | TSS |

- **Fills in the TSS descriptor** and loads it with `ltr`. The TSS matters
  for one field, `rsp0`, the stack the CPU switches to when an interrupt
  arrives in user mode. The scheduler sets it on every switch (see
  [processes](processes.md#kernel-stacks-and-trap-frames)).
- **Programs the PIT** (channel 0) to 100 Hz: divisor 11931 of 1.193182 MHz.
- **Remaps the PICs.** IRQ 0-7 go to vectors 32-39 and IRQ 8-15 to 40-47.
  Every line is masked except IRQ 0 (timer) and IRQ 1 (keyboard).
- **Reaches `kernel_entry`** through a far return. That code clears `ss`,
  sets `rsp` to `0xffff800000200000` (the boot stack, which the idle process
  keeps), and calls `kmain`.

## 6. `kmain`

[main.c](../main.c) clears `.bss` (the loader copied only the file contents)
and then initialises the kernel in this order:

| Call | What it does | Source |
| ---- | ------------ | ------ |
| `init_idt()` | Fills the IDT: CPU exceptions 0-19 (except the reserved 9 and 15), IRQ vectors 32, 33 and 39 (spurious), and the system call gate `0x80` with DPL 3 | [trap.c](../trap.c) |
| `init_memory()` | Reads the E820 map, puts every free 4 KiB frame above the kernel on the free list, prints the map | [memory.c](../memory.c) |
| `init_kvm()` | Builds the kernel map (all RAM, 2 MiB pages), which every process shares, and switches `CR3` to it | [memory.c](../memory.c) |
| `init_system_call()` | Fills the system call table | [syscall.c](../syscall.c) |
| `init_fs()` | Detects the ATA disk and mounts its FAT16 partition | [file.c](../file.c) |
| `init_process()` | Turns `kmain` into the idle process (pid 0) and loads `INIT` as pid 1 | [process.c](../process.c) |

`kmain` then returns into `idle_loop` in `kernel.asm`, which is `sti; hlt` in
a loop. Interrupts have been off since the loader entered protected mode,
so the first timer tick after the `sti` is the first interrupt the kernel
takes. It switches to `init`. From there on, see [processes](processes.md).

A normal boot prints the E820 map, then:

```
Total memory = 1023MB
Memory end = FFFF80003FE00000h
Memory Manager initialized...
File system: FAT16 on ATA disk, 8064KB
[jsh ]$
```

## Failure messages

| Message | Printed by | Cause |
| ------- | ---------- | ----- |
| `We have error in boot process.` | MBR | No BIOS extended disk services, or the loader could not be read |
| `jOS loader: CPU lacks long mode or 1 GiB pages` | stage 2 | Old CPU, or QEMU without `+pdpe1gb` |
| `jOS loader: E820 memory map unavailable` | stage 2 | The BIOS has no E820 |
| `jOS loader: cannot enable A20` | stage 2 | Fast A20 did not work |
| `jOS loader: no ATA boot disk found` | C stage | Nothing answered IDENTIFY on the primary master |
| `jOS loader: no valid FAT16 partition on the boot disk` | C stage | Bad MBR, partition table or FAT16 boot sector |
| `jOS loader: KERNEL.BIN not found` | C stage | The file is not in the root directory |
| `jOS loader: KERNEL.BIN has an invalid size` | C stage | Empty, or larger than 1 MiB |
| `jOS loader: KERNEL.BIN is corrupt or unreadable` | C stage | Broken cluster chain or a disk error |
| `[FATAL] Not enough memory for the kernel page tables` | kernel | No free frame for its 3 tables; no RAM size QEMU boots with gets here |
| `[FATAL] No ATA disk on the primary bus` | kernel | As for the loader |
| `[FATAL] Boot disk has no valid FAT16 partition` | kernel | As for the loader |
| `[FATAL] Not enough memory to start INIT` | kernel | Fewer free frames than the 21 `init` needs; even 3 MiB has plenty ([why](memory.md#what-a-process-costs)) |
| `[FATAL] Cannot load INIT from the boot disk` | kernel | `INIT` is missing, empty, larger than 1980 KiB or unreadable |

Disk errors also print an `[ata] ...` line first with the drive's status and
error registers.
