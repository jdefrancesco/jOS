#ifndef _VM_H
#define _VM_H

// x86-64 page tables built from 4 KiB frames, and the user address space
// (see memory.h for its layout). A page map is the kernel virtual address
// of a PML4.

#include <stdbool.h>
#include <stdint.h>

// Map [va, va + size) onto [pa, pa + size) with 2 MiB pages; all three must
// be 2 MiB aligned. Returns false if a table cannot be allocated.
bool map_large_pages(uint64_t map, uint64_t va, uint64_t pa, uint64_t size, uint64_t flags);

// A new page map with no user memory whose kernel half is kernel_map's,
// shared rather than copied. Returns 0 if out of memory.
uint64_t new_vm(uint64_t kernel_map);

// Give map a zeroed program image of image_size bytes at USER_BASE and a
// zeroed stack below USER_END. Returns false if memory runs out; whatever
// was mapped by then is freed with the map by free_vm.
bool setup_uvm(uint64_t map, uint64_t image_size);

// Give dst_map a private copy of every user page in src_map (for fork).
// Fails like setup_uvm.
bool copy_uvm(uint64_t dst_map, uint64_t src_map);

// Free map's user pages, the tables holding them and the PML4 itself. The
// shared kernel half is left alone.
void free_vm(uint64_t map);

// True if every byte of [addr, addr + size) lies in a user page of map.
// An empty range is fine anywhere in [USER_BASE, USER_END].
bool is_user_mapped(uint64_t map, uint64_t addr, uint64_t size);

#endif
