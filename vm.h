#ifndef _VM_H
#define _VM_H

/// @file
/// x86-64 page tables built from 4 KiB frames, and the user address space
/// (see memory.h for its layout). A page map is the kernel virtual address
/// of a PML4.

#include <stdbool.h>
#include <stdint.h>

/// @brief Map [va, va + size) onto [pa, pa + size) with 2 MiB pages.
/// @param map Page map to add to.
/// @param va First virtual address; 2 MiB aligned.
/// @param pa First physical address; 2 MiB aligned.
/// @param size Bytes to map; a multiple of 2 MiB.
/// @param flags PTE_* bits for every page.
/// @return false if a table cannot be allocated.
bool map_large_pages(uint64_t map, uint64_t va, uint64_t pa, uint64_t size, uint64_t flags);

/// @brief Make a new page map with no user memory.
/// @param kernel_map Page map whose kernel half is shared rather than
///        copied.
/// @return The new page map, or 0 if out of memory.
uint64_t new_vm(uint64_t kernel_map);

/// @brief Give map a zeroed program image at USER_BASE and a zeroed stack
///        below USER_END.
/// @param map Page map with no user memory yet.
/// @param image_size Bytes of program image; at most USER_IMAGE_MAX.
/// @return false if memory runs out; whatever was mapped by then is freed
///         with the map by free_vm.
bool setup_uvm(uint64_t map, uint64_t image_size);

/// @brief Give dst_map a private copy of every user page in src_map (for
///        fork).
/// @param dst_map Page map with no user memory yet.
/// @param src_map Page map to copy.
/// @return false if memory runs out, like setup_uvm.
bool copy_uvm(uint64_t dst_map, uint64_t src_map);

/// @brief Free map's user pages, the tables holding them and the PML4
///        itself. The shared kernel half is left alone.
/// @param map Page map no CPU is using.
void free_vm(uint64_t map);

/// @brief Does [addr, addr + size) lie in user pages of map?
/// @param map Page map to check.
/// @param addr First address of the range.
/// @param size Length of the range in bytes.
/// @return true if every byte lies in a user page of map. An empty range is
///         fine anywhere in [USER_BASE, USER_END].
bool is_user_mapped(uint64_t map, uint64_t addr, uint64_t size);

#endif
