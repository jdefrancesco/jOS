# Memory

jOS hands out memory in **4 KiB frames**, and every page table is one frame.
A process maps only the pages it uses: its program, its stack, and the
tables that hold them. The kernel maps all of RAM with 2 MiB pages, once,
and every process shares that mapping.

The code is in three places:

- [memory.c](../memory.c) and [memory.h](../memory.h): the frame
  allocator, the kernel map and the address space layout.
- [vm.c](../vm.c) and [vm.h](../vm.h): the page tables, written so the host
  unit test ([tests/test_vm.c](../tests/test_vm.c)) can run them.
- [process.c](../process.c): the kernel stacks, and how `fork` and `exec`
  use the rest.

## The big picture

### Physical memory

Once the kernel is running, physical memory is used like this:

```text
memory_end ┬ end of the highest free frame (at most 1 GiB)
           │ free frames, handed out by kalloc()
end        ┼ first free frame: the end of the kernel's .bss, rounded up to 4 KiB
           │ kernel .bss: the ten 16 KiB kernel stacks, the process table, ...
           │ kernel .text, .rodata, .data
0x200000   ┼ kernel image (KERNEL.BIN)
           │ ▲ boot stack, which the idle process keeps
           │ loader C stage (finished with)
0x100000   ┼
0x0b8000   ┤ VGA text buffer
0x020000   ┤ boot info block: the E820 memory map
0x000000   ┴ BIOS data
```

Only the frames between `end` and `memory_end` are ever allocated. Nothing
below `end` is handed out, not even the parts the loader has finished with.
[Boot](boot.md#physical-memory-during-boot) shows the same range while the
loader runs.

### Virtual memory

Every process sees the same layout. The bottom half of the address space
is its own; the top half is the kernel's and the same for everyone:

```text
0xffff800040000000 ┬ MAX_ADDR: nothing is mapped above this
                   │ all RAM, physical 0 upwards, 2 MiB pages, kernel only
0xffff800000000000 ┼ KERN_BASE
                   │ (non-canonical addresses: unusable)
0x0000000000600000 ┼ USER_END
                   │ the user window: program, gap, stack (4 KiB pages)
0x0000000000400000 ┼ USER_BASE
                   │ unmapped, so a NULL pointer faults
0x0000000000000000 ┴
```

### Who owns which tables

Each process has its own PML4 and its own tables for the user window. The
kernel half of every PML4 points at the same kernel tables, which
`init_kvm()` built once at boot:

```text
  sh's PML4                         ls's PML4
  ┌───────┐                         ┌───────┐
  │ [0]  ─┼─► PDPT ─► PD ─► PT      │ [0]  ─┼─► PDPT ─► PD ─► PT
  │       │   sh's own: 3 tables    │       │   ls's own: 3 tables
  │ [256]─┼──┐                      │ [256]─┼──┐
  └───────┘  │                      └───────┘  │
             └──────► kernel PDPT ◄────────────┘
                          │ [0]
                          ▼
                      kernel PD: [0] = 2 MiB at 0, [1] = 2 MiB at 0x200000, ...
```

## Physical frames

`init_memory()` reads the E820 map the loader left at `0x20000` (see
[boot](boot.md#2-stage-2-loader-real-mode)). It then walks every usable
(type 1) region and passes each whole 4 KiB frame in it to `kfree()`. Three
rules apply:

- **Only frames above the kernel.** Frames start above the linker symbol
  `end` (the end of the kernel's `.bss`, kernel stacks included), rounded
  up to 4 KiB.
- **Only the first gigabyte.** Frames must end below `MAX_ADDR`, physical
  1 GiB, because that is all the boot page tables map and all the kernel
  ever maps.
- **Only whole frames.** Partial frames at either end of a region are
  skipped.

The free frames form a singly linked list, and each free frame stores the
`next` pointer in its own first 8 bytes:

```c
void *kalloc(void);    // pop a frame, or NULL when out of memory
void  kfree(uint64_t); // push a frame back
```

Both work with **kernel virtual addresses** and assert that the frame is
aligned, above `end` and below the 1 GiB limit. Nothing zeroes a frame on
allocation; callers zero what they need. The list is last in, first out,
and boot frees frames from low to high, so `kalloc()` hands out the highest
frames first.

`init_memory()` also records:

- `memory_end`: the end of the highest free frame. The kernel maps up to
  here, rounded up to 2 MiB.
- `total_mem`: the sum of all usable E820 regions. `get_total_mem()` returns
  it in MiB, and the `totalmem` program prints it.
- `free_frames`: how many frames are on the list. `get_free_mem()` returns
  it in bytes, and so does the `freememu()` system call, which the
  end-to-end tests use to check that nothing leaks.

Converting between the two address kinds is a fixed offset:

```c
#define KERN_BASE 0xffff800000000000
#define P2V(p) ((uint64_t)(p) + KERN_BASE)   // physical -> kernel virtual
#define V2P(v) ((uint64_t)(v) - KERN_BASE)   // kernel virtual -> physical
```

## Page tables

x86-64 uses four levels of tables: PML4, PDPT, PD and PT. Each level is
indexed by nine bits of the virtual address, and each table is one 4 KiB
frame of 512 entries:

| Level | Address bits | An entry points to |
| ----- | ------------ | ------------------ |
| PML4 | 47-39 | a PDPT |
| PDPT | 38-30 | a PD |
| PD | 29-21 | a PT, or a 2 MiB page if `PTE_PS` is set (kernel half only) |
| PT | 20-12 | a 4 KiB page |

An entry holds the physical address of what it points to (bits 12-51,
`PTE_ADDR(e)`) and its flags in the low bits:

| Flag | Bit | Meaning |
| ---- | --- | ------- |
| `PTE_P` | 0 | Present. Without it the CPU faults |
| `PTE_W` | 1 | Writable |
| `PTE_U` | 2 | User mode may use it. Kernel mappings leave it out, so user code cannot touch kernel memory |
| `PTE_PS` | 7 | In a PD entry: a 2 MiB page, not a page table |

Every user page is writable, program text included.

### Following an address

The CPU walks the tables from the PML4 in `CR3`, taking nine bits of the
address at each level. Here is the top of a user stack, `0x5ffff0`:

| Level | Bits | Index | Leads to |
| ----- | ---- | ----- | -------- |
| PML4 | 47-39 | 0 | the process's PDPT |
| PDPT | 38-30 | 0 | its PD |
| PD | 29-21 | 2 | its PT (`0x400000`-`0x5fffff` is all PD entry 2) |
| PT | 20-12 | 511 | the top stack page |
| offset | 11-0 | `0xff0` | the byte within that page |

The whole user window is that one PT. Entry 0 is the first image page
(`0x400000`), entries 496-511 are the 16 stack pages (from `0x5f0000`), and
entry 495, the guard page, is always empty. That is why a process needs
exactly three tables of its own besides the PML4.

A kernel address stops one level earlier. Take `0xffff800000201234`, inside
the kernel's code:

| Level | Bits | Index | Leads to |
| ----- | ---- | ----- | -------- |
| PML4 | 47-39 | 256 | the shared kernel PDPT |
| PDPT | 38-30 | 0 | the kernel PD |
| PD | 29-21 | 1 | `PTE_PS` is set: the 2 MiB page at physical `0x200000` |
| offset | 20-0 | `0x1234` | physical `0x201234` |

### The functions in vm.c

`walk()` finds the entry for an address at a given level, creating missing
tables on the way when asked to. It never walks into a 2 MiB page.
Everything else in vm.c is built on it:

| Function | What it does |
| -------- | ------------ |
| `map_large_pages(map, va, pa, size, flags)` | Maps a range with 2 MiB pages. Only `init_kvm()` uses it |
| `new_vm(kernel_map)` | A new PML4 with no user memory whose kernel half points at the kernel map's tables |
| `setup_uvm(map, image_size)` | Maps zeroed pages for a program image and its stack (see below) |
| `copy_uvm(dst, src)` | Gives `dst` a private copy of every user page in `src`, for `fork` |
| `free_vm(map)` | Frees the user pages, the user tables and the PML4; never the kernel half |
| `is_user_mapped(map, addr, size)` | True if every byte of the range is in a user page of `map` |

A table entry above a user page gets `PTE_U` as well, because the CPU
requires it at every level. Kernel tables never have it.

When `setup_uvm()` or `copy_uvm()` runs out of memory part way, the pages
and tables it already mapped stay in the map. The caller frees the whole
map with `free_vm()`, so a failed `fork` or `exec` leaks nothing; the unit
test fails the allocator at every step to check this.

## Kernel address space

The boot page tables map the first 1 GiB twice, with 1 GiB pages. As soon as
it knows the memory map, the kernel replaces them. `init_kvm()` builds the
**kernel map**: a PML4 whose entry 256 maps `KERN_BASE` onwards onto
physical `0` .. `memory_end` (rounded up to 2 MiB) with 2 MiB pages. Then it
loads the kernel map into `CR3`. It needs three frames (PML4, PDPT and PD)
for up to 1 GiB of RAM.

After that:

- **Low addresses are unmapped.** There is no identity mapping, which leaves
  them free for user programs.
- **All usable RAM is reachable.** The kernel reaches any physical page,
  including the VGA text buffer at `P2V(0xb8000)`, by adding `KERN_BASE`.
  This is how it zeroes and copies frames that belong to other processes.
  Memory the firmware keeps for itself is reachable too when it lies below
  that end, as the BIOS areas and QEMU's ACPI tables do. `phys_to_virt(pa,
  size)` returns the kernel address of a physical range, or NULL if the map
  does not cover all of it (see [power off](power.md)).
- **Every process shares the kernel half.** `setup_kvm()` calls `new_vm()`,
  which copies the kernel map's PML4 entries 256-511 into a new PML4. Both
  then point at the same PDPT, so a process pays one frame for its PML4 and
  nothing for the kernel. Sharing is safe because the kernel map never
  changes after boot. The idle process runs on the kernel map itself.

Why 2 MiB pages here: one PD covers 1 GiB, so the whole kernel map is three
frames, and the kernel uses few TLB entries. The kernel half is never
split into smaller pages, so it gains nothing from 4 KiB ones.

## User address space

A process's memory lives in the 2 MiB window from `USER_BASE` (`0x400000`)
to `USER_END` (`0x600000`). `setup_uvm()` maps two parts of it with
`PTE_U`, and leaves the rest unmapped:

```text
0x600000 ┬ USER_END: top of the stack
         │ argument strings and argv[]       (written by exec)
         │ stack, growing down               USER_STACK_SIZE = 64 KiB, mapped
0x5f0000 ┼ USER_STACK_BOTTOM
         │ unmapped: at least one guard page
         ┼ end of the image, rounded up to 4 KiB
         │ .data and .bss (stored in the file as zeros)
         │ .rodata
0x400000 ┴ USER_BASE: .text, entry point = first byte (user/start.asm)
```

- **The image is exactly the file.** `exec` maps the file's size rounded up
  to 4 KiB, so the user link script ([user/link.lds](../user/link.lds))
  stores `.bss` in the flat binary as zeros instead of leaving it out. It
  also places `.lbss` and its kin, where `-mcmodel=large` puts objects over
  64 KiB.
- **The stack is fixed.** 64 KiB, mapped in full when the program starts.
  It does not grow.
- **The gap catches overflows.** The image can be at most
  `USER_IMAGE_MAX` = 2 MiB - 64 KiB - 4 KiB (1980 KiB). That always leaves
  at least one unmapped page below the stack, so a stack that runs out
  faults instead of overwriting the program.

A user access to anything unmapped, or to any kernel address, raises a page
fault, and the process exits with status 142 (128 + vector 14). See
[processes](processes.md#exit-statuses).

System calls check user pointers against the same page tables: a buffer is
valid only if `is_user_mapped()` finds every byte of it in a user page of
the caller. A pointer into the gap fails with -1 instead of faulting the
kernel. See [system calls](syscalls.md#validation).

## How processes use memory

| Event | Memory work |
| ----- | ----------- |
| Create (`alloc_new_process`) | Takes the slot's kernel stack; no frames yet |
| `fork` | `setup_kvm()` for the child's PML4, then `copy_uvm()` copies each of the parent's pages |
| `exec` | Builds a complete new page map, loads the program through it, and only then frees the old one |
| Reap after `exit` + `wait` | `free_vm()` frees every user page and table and the PML4 |

`exec` loads through the new map's own addresses: it switches `CR3` to the
new map, reads the file to `USER_BASE` and writes the arguments below
`USER_END`, then switches back. If anything fails (no such file, too big,
a read error, out of memory) it frees the new map and returns -1, and the
caller carries on as before.

### The life of `ls`

Typing `ls` at the prompt moves frames like this. The shell's image is two
pages and `ls`'s is one:

| Step | Frames taken | Frames freed | The new process holds |
| ---- | ------------ | ------------ | --------------------- |
| `sh` forks | 22: PML4, 3 tables, 2 image pages, 16 stack pages, all copied from `sh` | | 22 |
| The child execs `ls` | 21: PML4, 3 tables, 1 image page, 16 stack pages | 22: the copy of `sh` | 21 |
| `ls` exits | | | 21, until it is reaped |
| `sh` waits and reaps it | | 21 | nothing |

`exec` briefly holds both maps (43 frames here), because it builds the new
one before giving up the old. When `ls` is gone, the free count is back
where it started, which is exactly what `memtest`'s leak check measures
with `freememu()`.

## The TLB

The CPU caches translations in the TLB, and a stale entry would let a
process reach a frame that has been freed. jOS never has to flush single
entries (`invlpg`), because it never changes the tables of the address
space that is running:

- `fork` fills the child's map, which is not loaded.
- `exec` fills the new map, then switches to it before freeing the old one.
- A reaped process's map is freed by its parent, running on its own map.
- The kernel map never changes after boot.

Every switch writes `CR3`, which drops the old address space's entries.
None of this needs locking: there is one CPU, and the kernel runs with
interrupts off.

## Kernel stacks

Each process slot has a 16 KiB kernel stack (`KERNEL_STACK_SIZE`) in a
static array in process.c. They live in the kernel's `.bss`, below `end`,
so they are not frames and creating a process cannot run out of them. The
idle process keeps the boot stack below the kernel.

The array is 160 KiB, so `-mcmodel=large` puts it in `.lbss`, not `.bss`.
The kernel link script ([link.lds](../link.lds)) lists `.lbss` inside
`.bss`. Without that line the linker would place the array after `end`,
where `kalloc()` would hand the same memory out as free frames.

16 KiB leaves a wide margin: measured with `-fstack-usage`, the deepest
system call path needs about 3 KiB, of which `printk` alone takes 1.3 KiB.
Nothing detects an overflow, which would run into the next slot's stack.

## What a process costs

Count the frames one process holds:

| Frames | Count |
| ------ | ----- |
| PML4 | 1 |
| PDPT, PD and PT for the user window | 3 |
| Program image | file size / 4 KiB, rounded up |
| Stack | 16 |
| **A program under 4 KiB** | **21 frames = 84 KiB** |

The shell (`sh`, two pages) holds 22 frames. On top of that, the kernel map
takes 3 frames, and each process has its 16 KiB kernel stack in `.bss`.

QEMU will not boot with less than 3 MiB of RAM. That leaves about 170
frames (680 KiB) above the kernel, enough for `init`, the shell and a few
more programs. The end-to-end tests run there, where `memtest`'s fork
loop runs out of memory rather than process slots.

Running out of memory is therefore no longer something a RAM size can
trigger at boot. The kernel still checks: `init_kvm()` and starting `init`
print a `[FATAL]` message instead of an assertion if `kalloc()` fails (see
[boot](boot.md#failure-messages)).

## Checking memory

| Tool | What it shows |
| ---- | ------------- |
| `freememu()` | Free bytes right now. Equal counts before and after a piece of work mean nothing leaked |
| [user/memtest](../user/memtest/main.c) | Runs inside jOS: `.bss` and `.data`, fork's copy, the guard page, a stack overflow, system calls refusing the gap, `fork` running out cleanly, and no leaks |
| [tests/test_vm.c](../tests/test_vm.c) | Runs vm.c on the host against a fake allocator, with every allocation failing in turn |
| `totalmem` | Usable RAM in MiB, from the E820 map |

[Testing](testing.md) has the details. A kernel page fault prints
`[PANIC] Kernel trap 14` with the address in `CR2`.

## Limits

- **No heap.** There is no `sbrk` or `malloc`. A program uses its stack, or
  static arrays, which make its file bigger.
- **Everything up front.** `exec` maps the whole program and stack, and
  `fork` copies every page at once. There is no demand paging and no
  copy-on-write.
- **A fixed 64 KiB stack.** It never grows; past it the program faults.
- **Writable code.** User text and read-only data are writable, and nothing
  is marked no-execute.
- **One gigabyte.** RAM above 1 GiB is never used.
- **Unchecked kernel stacks.** A kernel stack overflow corrupts the next
  slot's stack without any warning.
