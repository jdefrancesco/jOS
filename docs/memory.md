# Memory

jOS manages memory in **2 MiB pages and nothing smaller**. The physical
allocator hands out 2 MiB pages, every mapping uses 2 MiB page-directory
entries, and each page table is itself a whole 2 MiB page. This keeps the
code short, at a cost in RAM that the last section quantifies.

The code is in [memory.c](../memory.c) and [memory.h](../memory.h).

## Physical pages

`init_memory()` reads the E820 map the loader left at `0x20000` (see
[boot](boot.md#2-stage-2-loader-real-mode)). It then walks every usable
(type 1) region and passes the whole 2 MiB pages in it to `kfree()`. Three
rules apply:

- **Only pages above the kernel.** Pages start above the linker symbol `end`
  (the end of the kernel's `.bss`), rounded up to 2 MiB. The kernel is
  loaded at `0x200000`, so the first free page is normally `0x400000`.
- **Only the first gigabyte.** Pages must end below `MAX_ADDR`, physical
  1 GiB, because that is all the boot page tables map and all the kernel
  ever maps.
- **Only whole pages.** Partial pages at either end of a region are skipped.

The free pages form a singly linked list, and each free page stores the
`next` pointer in its own first 8 bytes:

```c
void *kalloc(void);    // pop a page, or NULL when out of memory
void  kfree(uint64_t); // push a page back
```

Both work with **kernel virtual addresses** and assert that the page is
aligned, above `end` and below the 1 GiB limit. Nothing zeroes a page on
allocation; callers `memset` what they need.

`init_memory()` also records:

- `memory_end`: the end of the highest free page. The kernel maps up to here.
- `total_mem`: the sum of all usable E820 regions. `get_total_mem()` returns
  it in MiB, and the `totalmem` program prints it.

Converting between the two address kinds is a fixed offset:

```c
#define KERN_BASE 0xffff800000000000
#define P2V(p) ((uint64_t)(p) + KERN_BASE)   // physical -> kernel virtual
#define V2P(v) ((uint64_t)(v) - KERN_BASE)   // kernel virtual -> physical
```

## Page tables

x86-64 uses four levels of tables: PML4, PDPT, PD and PT. jOS stops at the
page directory: each PD entry maps a 2 MiB page directly (bit 7, `PTE_ENTRY`,
is set). Each table level is indexed by nine bits of the virtual address:

| Level | Address bits | Helper in memory.c |
| ----- | ------------ | ------------------ |
| PML4 | 47-39 | `find_pml4t_entry()` |
| PDPT | 38-30 | `find_pdpt_entry()` |
| PD (2 MiB leaf) | 29-21 | `map_pages()`, `free_pages()` |

`map_pages(map, start, end, phys, flags)` maps a virtual range to a physical
range. If a PDPT or PD is missing, the walk creates it with `kalloc()`. A
table needs only 4 KiB, but it gets a whole 2 MiB page.

The flags are `PTE_P` (present), `PTE_W` (writable) and `PTE_U` (user
accessible). Kernel mappings omit `PTE_U`, so user code cannot touch kernel
memory.

## Kernel address space

The boot page tables map the first 1 GiB twice, with 1 GiB pages. As soon as
it knows the memory map, the kernel replaces them. `init_kvm()` calls
`setup_kvm()`, which builds a new PML4 mapping `KERN_BASE` .. `P2V(memory_end)`
onto physical `0` .. `memory_end` with 2 MiB pages, and loads it into `CR3`.

After that:

- **Low addresses are unmapped.** There is no identity mapping, which leaves
  them free for user programs.
- **All usable RAM is reachable.** The kernel reaches any physical page,
  including the VGA text buffer at `P2V(0xb8000)`, by adding `KERN_BASE`.
- **Every process gets the same kernel mapping.** Each one gets its own copy
  of these tables from `setup_kvm()`, so the kernel stays mapped whichever
  process is running. The idle process keeps the tables from `init_kvm()`.

## User address space

A process owns exactly one user page, mapped by `setup_uvm()` at
`USER_BASE` (`0x400000`) with `PTE_U`:

```
0x600000 ┬ USER_END: top of the stack
         │ argument strings and argv[]       (written by exec)
         │ stack, growing down               (USER_STACK_SIZE = 64 KiB reserved)
         │ ...
         │ .bss (zeroed: exec clears the whole page)
         │ .data, .rodata
0x400000 ┴ USER_BASE: .text, entry point = first byte (user/start.asm)
```

The program image can be up to `USER_IMAGE_MAX` = 2 MiB - 64 KiB. Nothing
enforces the 64 KiB stack reserve: there is no guard page, so a runaway
stack would overwrite the program's data.

Everything outside `0x400000`-`0x600000` below the kernel half is unmapped.
A user access there, or to any kernel address, raises a page fault, and the
process exits with status 142 (128 + vector 14). See
[processes](processes.md#exit-statuses).

System calls rely on this layout to check user pointers: a buffer is valid
only if it lies inside `[USER_BASE, USER_END)`. See
[system calls](syscalls.md#validation).

## How processes use memory

| Event | Memory work |
| ----- | ----------- |
| Create (`alloc_new_process`) | `kalloc()` a 2 MiB kernel stack; `setup_kvm()` for the page tables |
| `fork` | `copy_uvm()`: `setup_uvm()` a fresh user page and copy all 2 MiB from the parent |
| `exec` | Zero the existing user page in place and load the new program into it |
| Reap after `exit` + `wait` | `free_vm()` frees the user page and every page table; the kernel stack is freed too |

`free_vm()` frees the user page and then the page tables themselves. It
never frees the physical pages behind the kernel mapping, because they are
shared, not owned.

## What a process costs

Count the 2 MiB pages one process holds:

| Page | Count |
| ---- | ----- |
| PML4 | 1 |
| PDPT + PD for the kernel half (PML4 entry 256) | 2 |
| PDPT + PD for the user page (PML4 entry 0) | 2 |
| User page | 1 |
| Kernel stack (`STACK_SIZE`) | 1 |
| **Total** | **7 pages = 14 MiB** |

On top of that the kernel's own tables take 3 pages, and nothing below
`0x400000` is allocatable. Running one command from the shell means three
live processes (`init`, `sh` and the command), about 52 MiB in all. That is
why the end-to-end tests boot with 64 MiB. The kernel's checks at 8 and
16 MiB (see [boot](boot.md#failure-messages)) fail cleanly with a message
instead of an assertion.

Moving to 4 KiB pages, with each page table in a 4 KiB frame, would shrink
a small program to a handful of frames. It is on the TODO list after
writable files.
