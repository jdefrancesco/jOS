#ifndef _MEMORY_H
#define _MEMORY_H

#include <stdint.h>
#include <stdbool.h>

#include "bootinfo.h"

// As some memory regions aren't available to us, we track
// such info with this data structure.
struct free_mem_region_t {
    uint64_t address;
    uint64_t length;
};

struct page_t {
    struct page_t *next;
};

// Define our types for various page table levels.
typedef uint64_t PDE;
typedef PDE* PD;
typedef PD* PDPTR;

// Page is present.
#define PTE_P 1
// Page is writable
#define PTE_W 2
// Page is accessible from user mode (Ring3)
#define PTE_U 4

#define PTE_ENTRY 0x80
// Base address where our kernel will be after we get to HIGH MEM (VA).
#define KERN_BASE 0xffff800000000000
// 2 MB Page size.
#define PAGE_SIZE (2 * 1024 * 1024)

// The next to Macros convert from phys to virt addresses and vice-versa.
// Need to take care of alignment which is why we shift things around.
#define PA_UP(v) ((((uint64_t) (v) + PAGE_SIZE-1) >> 21 ) << 21)
#define PA_DOWN(v) (((uint64_t) (v) >> 21) << 21)

// Convert kernel virtual (linear is more accurate) address Macros.
#define P2V(p) ((uint64_t) (p) + KERN_BASE)
#define V2P(v) ((uint64_t) (v) - KERN_BASE)

// Page attributes for PDE Table. We clear lower 12 bits.
#define PDE_ADDR(p) (((uint64_t)p >> 12) << 12)
// Page attributes for PTE entry. Clear lower 21 bits.
#define PTE_ADDR(p) (((uint64_t)p >> 21) << 21)

// Kernel has 1GB VMA. This represents the end of that address space.
#define MAX_ADDR 0xffff800040000000

// Every user process owns one 2MB page at USER_BASE: its program image at the
// bottom and its stack growing down from USER_END.
#define USER_BASE 0x400000
#define USER_END (USER_BASE + PAGE_SIZE)
#define USER_STACK_SIZE (64 * 1024)
#define USER_IMAGE_MAX (PAGE_SIZE - USER_STACK_SIZE)

/* ******************************
 * Function Prototypes..
 * ******************************
 */

void init_memory(void);
void * kalloc(void);
void kfree(uint64_t v);
bool map_pages(uint64_t map, uint64_t v, uint64_t e, uint64_t pa, uint32_t attribute);
void switch_vm(uint64_t map);
void init_kvm(void);
void free_pages(uint64_t map, uint64_t vstart, uint64_t vend);
void load_cr3(uint64_t map);
uint64_t read_cr3(void);
void *setup_uvm(uint64_t map);
bool copy_uvm(uint64_t dst_map, uint64_t src_map);
uint64_t setup_kvm(void);
void free_vm(uint64_t map);
uint64_t get_total_mem(void);
uint64_t get_ramdisk_size(void);

#endif
