#ifndef _MEMORY_H
#define _MEMORY_H

/// @file
/// @brief Physical memory layout, the frame allocator and the kernel's
///        address space (memory.c).

#include <stdint.h>
#include <stdbool.h>

#include "bootinfo.h"

// A usable RAM region from the E820 map.
struct free_mem_region_t {
    uint64_t address;
    uint64_t length;
};

// A free frame on the free list holds the pointer to the next one.
struct page_t {
    struct page_t *next;
};

// Page table entry bits.
#define PTE_P 1     // present
#define PTE_W 2     // writable
#define PTE_U 4     // user mode may access it
#define PTE_PS 0x80 // in a page directory: maps a 2 MiB page, not a page table
// The physical address an entry points to (bits 12-51).
#define PTE_ADDR(e) ((uint64_t)(e) & 0x000ffffffffff000ULL)

// Memory is handed out in 4 KiB frames, and every page table is one frame.
// Only the kernel's mapping of RAM uses 2 MiB pages.
#define PAGE_SIZE 4096
#define LARGE_PAGE_SIZE (2 * 1024 * 1024)
#define PAGE_UP(v) (((uint64_t)(v) + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1))
#define PAGE_DOWN(v) ((uint64_t)(v) & ~(uint64_t)(PAGE_SIZE - 1))
#define LARGE_PAGE_UP(v) (((uint64_t)(v) + LARGE_PAGE_SIZE - 1) & ~(uint64_t)(LARGE_PAGE_SIZE - 1))

// The kernel sees all RAM at KERN_BASE + its physical address.
#define KERN_BASE 0xffff800000000000
#define P2V(p) ((uint64_t) (p) + KERN_BASE)
#define V2P(v) ((uint64_t) (v) - KERN_BASE)

// Kernel has 1GB VMA. This represents the end of that address space.
#define MAX_ADDR 0xffff800040000000

// A process's memory lives in the 2 MiB window [USER_BASE, USER_END): its
// program image from USER_BASE up, then its heap from the next page up
// (grown by sbrk), its stack in the top USER_STACK_SIZE bytes, and nothing
// mapped in between. A stack that outgrows its pages faults instead of
// running into the heap or the program.
#define USER_BASE 0x400000
#define USER_END (USER_BASE + LARGE_PAGE_SIZE)
#define USER_STACK_SIZE (64 * 1024)
#define USER_STACK_BOTTOM (USER_END - USER_STACK_SIZE)
// Neither the largest image nor the largest heap reaches the unmapped guard
// page below the stack.
#define USER_HEAP_LIMIT (USER_STACK_BOTTOM - PAGE_SIZE)
#define USER_IMAGE_MAX (USER_HEAP_LIMIT - USER_BASE)

/* ******************************
 * Function Prototypes..
 * ******************************
 */

void init_memory(void);
void *kalloc(void);
void kfree(uint64_t v);
/// @brief Get the amount of usable RAM.
/// @return Usable RAM in MiB, from the E820 map.
uint64_t get_total_mem(void);
/// @brief Get the amount of free memory.
/// @return Bytes of free frames the kernel can still hand out.
uint64_t get_free_mem(void);

void init_kvm(void);
/// @brief Get the kernel's address for physical memory.
///
/// The kernel map covers RAM up to the last free frame, rounded up to
/// 2 MiB, and so the BIOS areas below 1 MiB too. Matches acpi_map_fn.
/// @param pa Physical address.
/// @param size Bytes that must all be mapped.
/// @return The kernel's address for size bytes of physical memory at pa,
///         or NULL if the kernel map does not cover them all.
const void *phys_to_virt(uint64_t pa, uint64_t size);
/// @brief Make a page map for a new process.
/// @return A new page map holding only the kernel's half, or 0 if out of
///         memory.
uint64_t setup_kvm(void);
void switch_vm(uint64_t map);
/// @brief Load CR3 (trap_asm.asm), switching address spaces.
/// @param map Physical address of a PML4.
void load_cr3(uint64_t map);
/// @brief Read CR3 (trap_asm.asm).
/// @return Physical address of the PML4 in use.
uint64_t read_cr3(void);

#endif
