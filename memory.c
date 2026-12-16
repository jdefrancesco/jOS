/// @file
/// memory.c - the physical frame allocator and the kernel's address space.
///
/// init_memory puts every 4 KiB frame of usable RAM above the kernel and
/// below 1 GiB on a free list. init_kvm then maps all of that RAM at
/// KERN_BASE with 2 MiB pages. That kernel map is built once: every process's
/// page map shares it (see vm.c).
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "klib.h"
#include "memory.h"
#include "vm.h"
#include "print.h"
#include "debug.h"

#define E820_USABLE 1

static void free_region(uint64_t v, uint64_t e);

static struct free_mem_region_t free_mem_region[E820_MAX_ENTRIES];
static struct page_t free_memory;
// End of the highest free frame, as a kernel virtual address.
static uint64_t memory_end;
// Bytes of usable RAM, and frames on the free list.
static uint64_t total_mem;
static uint64_t free_frames;
// The page map holding only the kernel half, which every process shares.
static uint64_t kernel_map;

extern char end;

/// @brief Read the memory map the loader got from the BIOS and free every
///        frame the kernel may use.
void init_memory(void)
{
    const struct boot_info_t *info = (const struct boot_info_t *)P2V(BOOT_INFO_ADDR);
    uint32_t count = info->e820_count;
    const struct e820_t *mem_map = info->e820;
    // Store count of free memory regions.
    int free_region_count = 0;

    // Make sure number of memory regions is less than fifty.
    ASSERT(count <= E820_MAX_ENTRIES);

    for (uint32_t i = 0; i < count; i++) {
        if (mem_map[i].type == E820_USABLE) {
            free_mem_region[free_region_count].address = mem_map[i].address;
            free_mem_region[free_region_count].length = mem_map[i].length;
            total_mem += mem_map[i].length;
            free_region_count++;
        }

        printk("%x  %uKB %u\n", mem_map[i].address, mem_map[i].length/1024, (uint64_t)mem_map[i].type);
    }

    for (int32_t i = 0; i < free_region_count; i++) {
        // We need vstart and vend to use VA
        uint64_t vstart = P2V(free_mem_region[i].address);
        uint64_t vend = vstart + free_mem_region[i].length;

        // We need address of end since its provided by linker script it's not a variable, it's treated as symbol.
        if (vstart > (uint64_t)&end) {
            free_region(vstart, vend);
        } else if (vend > (uint64_t)&end) {
            free_region((uint64_t)&end, vend);
        }
    }

    printk("Total memory = %uMB\n", total_mem/1024/1024);
    printk("Memory end = %x\n", memory_end);
}

uint64_t get_total_mem(void)
{
    return total_mem / 1024 / 1024;
}

uint64_t get_free_mem(void)
{
    return free_frames * PAGE_SIZE;
}

/// @brief Free the whole frames of a usable region that lie below MAX_ADDR.
/// @param v Kernel virtual address where the region starts.
/// @param e Kernel virtual address where it ends.
static void free_region(uint64_t v, uint64_t e)
{
    uint64_t limit = e < MAX_ADDR ? e : MAX_ADDR;

    for (uint64_t frame = PAGE_UP(v); frame + PAGE_SIZE <= limit; frame += PAGE_SIZE) {
        kfree(frame);
        if (frame + PAGE_SIZE > memory_end) {
            memory_end = frame + PAGE_SIZE;
        }
    }
}

/// @brief Put a frame back on the free list.
/// @param v Kernel virtual address of a page-aligned frame above the kernel
///        and below MAX_ADDR.
void kfree(uint64_t v)
{
    ASSERT((v % PAGE_SIZE) == 0);
    ASSERT(v >= (uint64_t)&end);
    ASSERT(v + PAGE_SIZE <= MAX_ADDR);

    struct page_t *page_addr = (struct page_t *)v;
    page_addr->next = free_memory.next;
    free_memory.next = page_addr;
    free_frames++;
}

/// @brief Take a frame off the free list. The frame is not zeroed.
/// @return Its kernel virtual address, or NULL when memory runs out.
void *kalloc(void)
{
    struct page_t *page_addr = free_memory.next;

    if (page_addr != NULL) {
        ASSERT((uint64_t)page_addr % PAGE_SIZE == 0);
        ASSERT((uint64_t)page_addr >= (uint64_t)&end);
        ASSERT((uint64_t)page_addr + PAGE_SIZE <= MAX_ADDR);
        free_memory.next = page_addr->next;
        free_frames--;
    }
    return page_addr;
}

/// @brief Make map the active page map.
/// @param map Kernel virtual address of a PML4.
void switch_vm(uint64_t map)
{
    // CR3 Needs physical address.
    load_cr3(V2P(map));
}

uint64_t setup_kvm(void)
{
    return new_vm(kernel_map);
}

/// @brief Stop boot: there is not enough memory for the kernel map.
static void __attribute__((noreturn)) fail_kernel_map(void)
{
    printk("[FATAL] Not enough memory for the kernel page tables\n");
    ASSERT(0);
}

/// @brief Get the size of the kernel map.
/// @return Bytes of physical memory the kernel map covers, from address 0.
static uint64_t kernel_map_size(void)
{
    return LARGE_PAGE_UP(V2P(memory_end));
}

/// @brief Replace the boot page tables with the kernel map.
///
/// It maps RAM from physical 0 up to the last free frame (rounded up to
/// 2 MiB) at KERN_BASE, and nothing at low addresses.
void init_kvm(void)
{
    uint64_t size = kernel_map_size();

    kernel_map = (uint64_t)kalloc();
    if (kernel_map == 0) {
        fail_kernel_map();
    }
    memset((void *)kernel_map, 0, PAGE_SIZE);
    ASSERT(size <= V2P(MAX_ADDR));
    if (!map_large_pages(kernel_map, KERN_BASE, 0, size, PTE_P | PTE_W)) {
        fail_kernel_map();
    }
    switch_vm(kernel_map);
    printk("Memory Manager initialized...\n");
}

const void *phys_to_virt(uint64_t pa, uint64_t size)
{
    uint64_t mapped = kernel_map_size();

    if (pa > mapped || size > mapped - pa) {
        return NULL;
    }
    return (const void *)P2V(pa);
}
