/// @file
/// vm.c - x86-64 page tables and the user address space.
///
/// Every table is one 4 KiB frame from kalloc. A page map's kernel half
/// (PML4 entries 256-511) is the kernel map's, which init_kvm builds once
/// with 2 MiB pages; every process shares it, so only the user half belongs
/// to a process. User memory is 4 KiB pages inside [USER_BASE, USER_END),
/// all of them user-writable.
///
/// No locking: the kernel runs on one CPU with interrupts off.
#include <stddef.h>

#include "vm.h"
#include "memory.h"
#include "debug.h"

#define LEVEL_PT 1   // entries map 4 KiB pages
#define LEVEL_PD 2   // entries map 2 MiB pages or point to page tables
#define LEVEL_PDPT 3
#define LEVEL_PML4 4
#define PAGE_SHIFT 12
#define INDEX_BITS 9
#define TABLE_ENTRIES 512
#define USER_HALF_ENTRIES 256 // PML4 entries below KERN_BASE
#define WORDS_PER_PAGE (PAGE_SIZE / sizeof(uint64_t))
#define USER_PAGE_FLAGS (PTE_P | PTE_W | PTE_U)
#define USER_ACCESS (PTE_P | PTE_U)

/// @brief Index of the entry for va in a table at level.
/// @param va Virtual address.
/// @param level LEVEL_PT up to LEVEL_PML4.
/// @return The 9 bits of va that select the entry.
static unsigned int table_index(uint64_t va, int level)
{
    return (unsigned int)(va >> (PAGE_SHIFT + INDEX_BITS * (level - 1))) & (TABLE_ENTRIES - 1);
}

/// @brief Copy one 4 KiB page.
/// @param[out] dst Destination frame.
/// @param src Source frame.
static void copy_page(uint64_t *dst, const uint64_t *src)
{
    for (size_t i = 0; i < WORDS_PER_PAGE; i++) {
        dst[i] = src[i];
    }
}

/// @brief Allocate a zeroed frame.
/// @return The frame, or NULL when memory runs out.
static uint64_t *alloc_zeroed(void)
{
    uint64_t *frame = kalloc();

    if (frame != NULL) {
        for (size_t i = 0; i < WORDS_PER_PAGE; i++) {
            frame[i] = 0;
        }
    }
    return frame;
}

/// @brief Find the entry that maps va at level leaf.
///
/// Large pages are never walked into.
/// @param map Page map to walk.
/// @param va Virtual address.
/// @param leaf Level of the entry wanted.
/// @param create Allocate missing tables on the way instead of failing.
/// @param table_flags Flags for the entries that link in new tables.
/// @return The entry, or NULL if a table is missing (without create),
///         memory runs out, or a large page is in the way.
static uint64_t *walk(uint64_t map, uint64_t va, int leaf, bool create, uint64_t table_flags)
{
    uint64_t *table = (uint64_t *)map;

    for (int level = LEVEL_PML4; level > leaf; level--) {
        uint64_t *entry = &table[table_index(va, level)];

        if ((*entry & PTE_P) == 0) {
            uint64_t *next = create ? alloc_zeroed() : NULL;
            if (next == NULL) {
                return NULL;
            }
            *entry = V2P(next) | table_flags;
        } else if ((*entry & PTE_PS) != 0) {
            return NULL;
        }
        table = (uint64_t *)P2V(PTE_ADDR(*entry));
    }
    return &table[table_index(va, leaf)];
}

/// @brief Point the level-leaf entry for va at pa.
/// @param map Page map to add to.
/// @param va Virtual address; must not be mapped yet.
/// @param pa Physical address of the page.
/// @param leaf LEVEL_PT for a 4 KiB page, LEVEL_PD for a 2 MiB one.
/// @param flags PTE_* bits for the entry.
/// @return false if a table cannot be allocated.
static bool map_one(uint64_t map, uint64_t va, uint64_t pa, int leaf, uint64_t flags)
{
    // A table is user-accessible if what it leads to is; the leaf decides.
    uint64_t *entry = walk(map, va, leaf, true, PTE_P | PTE_W | (flags & PTE_U));

    if (entry == NULL) {
        return false;
    }
    ASSERT((*entry & PTE_P) == 0);
    *entry = pa | flags;
    return true;
}

bool map_large_pages(uint64_t map, uint64_t va, uint64_t pa, uint64_t size, uint64_t flags)
{
    ASSERT(va % LARGE_PAGE_SIZE == 0 && pa % LARGE_PAGE_SIZE == 0 && size % LARGE_PAGE_SIZE == 0);

    for (uint64_t offset = 0; offset < size; offset += LARGE_PAGE_SIZE) {
        if (!map_one(map, va + offset, pa + offset, LEVEL_PD, flags | PTE_PS)) {
            return false;
        }
    }
    return true;
}

uint64_t new_vm(uint64_t kernel_map)
{
    const uint64_t *kernel = (const uint64_t *)kernel_map;
    uint64_t *map = alloc_zeroed();

    if (map == NULL) {
        return 0;
    }
    for (int i = USER_HALF_ENTRIES; i < TABLE_ENTRIES; i++) {
        map[i] = kernel[i];
    }
    return (uint64_t)map;
}

/// @brief Map zeroed user pages over [va, va + size).
/// @param map Page map to add to.
/// @param va First address; page aligned.
/// @param size Bytes to map; a multiple of PAGE_SIZE.
/// @return false if memory runs out. Pages mapped by then stay in map.
static bool alloc_user(uint64_t map, uint64_t va, uint64_t size)
{
    for (uint64_t page = va; page < va + size; page += PAGE_SIZE) {
        uint64_t *frame = alloc_zeroed();

        if (frame == NULL) {
            return false;
        }
        if (!map_one(map, page, V2P(frame), LEVEL_PT, USER_PAGE_FLAGS)) {
            kfree((uint64_t)frame);
            return false;
        }
    }
    return true;
}

bool setup_uvm(uint64_t map, uint64_t image_size)
{
    ASSERT(image_size <= USER_IMAGE_MAX);

    return alloc_user(map, USER_BASE, PAGE_UP(image_size)) &&
           alloc_user(map, USER_STACK_BOTTOM, USER_STACK_SIZE);
}

bool copy_uvm(uint64_t dst_map, uint64_t src_map)
{
    for (uint64_t va = USER_BASE; va < USER_END; va += PAGE_SIZE) {
        const uint64_t *src = walk(src_map, va, LEVEL_PT, false, 0);
        uint64_t *frame;

        if (src == NULL || (*src & PTE_P) == 0) {
            continue;
        }
        frame = kalloc();
        if (frame == NULL) {
            return false;
        }
        copy_page(frame, (const uint64_t *)P2V(PTE_ADDR(*src)));
        if (!map_one(dst_map, va, V2P(frame), LEVEL_PT, *src & USER_PAGE_FLAGS)) {
            kfree((uint64_t)frame);
            return false;
        }
    }
    return true;
}

/// @brief Free a user table at level and everything it maps.
/// @param table Table in the user half of a page map.
/// @param level The table's level.
static void free_table(uint64_t *table, int level)
{
    for (int i = 0; i < TABLE_ENTRIES; i++) {
        uint64_t entry = table[i];

        if ((entry & PTE_P) == 0) {
            continue;
        }
        // Only the shared kernel half has large pages.
        ASSERT((entry & PTE_PS) == 0);
        if (level == LEVEL_PT) {
            kfree(P2V(PTE_ADDR(entry)));
        } else {
            free_table((uint64_t *)P2V(PTE_ADDR(entry)), level - 1);
        }
    }
    kfree((uint64_t)table);
}

void free_vm(uint64_t map)
{
    const uint64_t *pml4 = (const uint64_t *)map;

    for (int i = 0; i < USER_HALF_ENTRIES; i++) {
        if ((pml4[i] & PTE_P) != 0) {
            free_table((uint64_t *)P2V(PTE_ADDR(pml4[i])), LEVEL_PDPT);
        }
    }
    kfree(map);
}

bool is_user_mapped(uint64_t map, uint64_t addr, uint64_t size)
{
    if (addr < USER_BASE || addr > USER_END || size > USER_END - addr) {
        return false;
    }
    for (uint64_t page = PAGE_DOWN(addr); page < addr + size; page += PAGE_SIZE) {
        const uint64_t *pte = walk(map, page, LEVEL_PT, false, 0);

        if (pte == NULL || (*pte & USER_ACCESS) != USER_ACCESS) {
            return false;
        }
    }
    return true;
}
