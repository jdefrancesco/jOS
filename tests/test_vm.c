// Host unit tests for vm.c: page tables built from 4 KiB frames, the user
// address space layout, fork's copy, freeing, and user pointer checks.
// Built and run by `make test`.
//
// kalloc/kfree come from a fake arena of frames. It counts the frames that
// are out, rejects bad and double frees, fills new frames with garbage (so
// missing zeroing shows) and can be told to run out. Host pointers stand in
// for kernel virtual addresses: P2V and V2P are plain unsigned arithmetic,
// so page table entries hold "physical" addresses that convert straight
// back to the arena.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../debug.h"
#include "../memory.h"
#include "../vm.h"

#define ARENA_FRAMES 640
#define FRESH_BYTE 0xAA // what kalloc hands out
#define FREED_BYTE 0xDD // what kfree leaves behind
#define NO_LIMIT (-1)
#define LEVEL_PT 1
#define LEVEL_PD 2
#define LEVEL_PML4 4
#define INDEX_BITS 9
#define TABLE_ENTRIES 512
#define KERNEL_PML4_INDEX 256
#define KERNEL_MAP_SIZE (4 * LARGE_PAGE_SIZE)
#define KERNEL_TABLES 3 // PML4, PDPT and PD of the kernel map
#define USER_TABLES 3   // PDPT, PD and PT for the user window
#define IMAGE_SIZE 5000 // two pages, the second one partly used
#define IMAGE_PAGES 2
#define IMAGE_END (USER_BASE + IMAGE_PAGES * PAGE_SIZE)
#define STACK_PAGES (USER_STACK_SIZE / PAGE_SIZE)
#define PROCESS_FRAMES (1 + USER_TABLES + IMAGE_PAGES + STACK_PAGES)
#define USER_RW (PTE_P | PTE_W | PTE_U)
#define PATTERN_A 0x5A
#define PATTERN_B 0xC3

static int failures;
static int checks;

#define CHECK(cond) do {                                                \
    checks++;                                                           \
    if (!(cond)) {                                                      \
        failures++;                                                     \
        fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                                   \
} while (0)

// ---- fake frame allocator ------------------------------------------------

static uint8_t arena[ARENA_FRAMES][PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
static bool in_use[ARENA_FRAMES];
static int allocated;   // frames handed out and not freed yet
static int allocs_left; // kalloc fails once this reaches 0; NO_LIMIT = never

static void reset_arena(void)
{
    memset(in_use, 0, sizeof(in_use));
    allocated = 0;
    allocs_left = NO_LIMIT;
}

void *kalloc(void)
{
    if (allocs_left == 0) {
        return NULL;
    }
    for (int i = 0; i < ARENA_FRAMES; i++) {
        if (!in_use[i]) {
            in_use[i] = true;
            allocated++;
            if (allocs_left > 0) {
                allocs_left--;
            }
            memset(arena[i], FRESH_BYTE, PAGE_SIZE);
            return arena[i];
        }
    }
    fprintf(stderr, "  arena too small\n");
    abort();
}

void kfree(uint64_t v)
{
    uint64_t offset = v - (uint64_t)arena;
    uint64_t frame = offset / PAGE_SIZE;

    checks++;
    if (v < (uint64_t)arena || frame >= ARENA_FRAMES || offset % PAGE_SIZE != 0 || !in_use[frame]) {
        failures++;
        fprintf(stderr, "  FAIL: bad or double kfree of %llx\n", (unsigned long long)v);
        return;
    }
    in_use[frame] = false;
    allocated--;
    memset(arena[frame], FREED_BYTE, PAGE_SIZE);
}

void error_check(char *file, uint64_t line)
{
    fprintf(stderr, "  ASSERT failed at %s:%llu\n", file, (unsigned long long)line);
    abort();
}

// ---- an independent page table reader ------------------------------------

static unsigned int index_at(uint64_t va, int level)
{
    return (unsigned int)(va >> (12 + INDEX_BITS * (level - 1))) & (TABLE_ENTRIES - 1);
}

// The entry for va in the table at level (4 = PML4 ... 1 = page table), or
// NULL if a table on the way is missing.
static uint64_t *entry_at(uint64_t map, uint64_t va, int level)
{
    uint64_t *table = (uint64_t *)map;

    for (int l = LEVEL_PML4; l > level; l--) {
        uint64_t entry = table[index_at(va, l)];
        if ((entry & PTE_P) == 0 || (entry & PTE_PS) != 0) {
            return NULL;
        }
        table = (uint64_t *)P2V(PTE_ADDR(entry));
    }
    return &table[index_at(va, level)];
}

// Host pointer to the byte at user address va, or NULL if it is unmapped.
static uint8_t *user_byte(uint64_t map, uint64_t va)
{
    const uint64_t *pte = entry_at(map, va, LEVEL_PT);

    if (pte == NULL || (*pte & PTE_P) == 0) {
        return NULL;
    }
    return (uint8_t *)P2V(PTE_ADDR(*pte)) + va % PAGE_SIZE;
}

// True if every page mapped in the user window is zeroed and user-writable,
// and so is every table above it.
static bool user_pages_are_clean(uint64_t map)
{
    for (int level = LEVEL_PML4; level > LEVEL_PT; level--) {
        const uint64_t *entry = entry_at(map, USER_BASE, level);
        if (entry == NULL || (*entry & USER_RW) != USER_RW) {
            return false;
        }
    }
    for (uint64_t va = USER_BASE; va < USER_END; va += PAGE_SIZE) {
        const uint64_t *pte = entry_at(map, va, LEVEL_PT);
        if ((*pte & PTE_P) == 0) {
            continue;
        }
        if ((*pte & USER_RW) != USER_RW) {
            return false;
        }
        for (int i = 0; i < PAGE_SIZE; i++) {
            if (user_byte(map, va)[i] != 0) {
                return false;
            }
        }
    }
    return true;
}

// True if a and b map the same user pages with the same contents.
static bool same_user_memory(uint64_t a, uint64_t b)
{
    for (uint64_t va = USER_BASE; va < USER_END; va += PAGE_SIZE) {
        const uint8_t *page_a = user_byte(a, va);
        const uint8_t *page_b = user_byte(b, va);
        if ((page_a == NULL) != (page_b == NULL)) {
            return false;
        }
        if (page_a != NULL && memcmp(page_a, page_b, PAGE_SIZE) != 0) {
            return false;
        }
    }
    return true;
}

static uint64_t zeroed_frame(void)
{
    void *frame = kalloc();
    memset(frame, 0, PAGE_SIZE);
    return (uint64_t)frame;
}

// A kernel map like init_kvm's, over the first KERNEL_MAP_SIZE bytes.
static uint64_t make_kernel_map(void)
{
    uint64_t map = zeroed_frame();
    CHECK(map_large_pages(map, KERN_BASE, 0, KERNEL_MAP_SIZE, PTE_P | PTE_W));
    return map;
}

// A process map with an IMAGE_SIZE program, on a fresh arena.
static uint64_t make_process(uint64_t *kernel)
{
    uint64_t map;

    reset_arena();
    *kernel = make_kernel_map();
    map = new_vm(*kernel);
    CHECK(map != 0 && setup_uvm(map, IMAGE_SIZE));
    return map;
}

// ---- tests ---------------------------------------------------------------

static void test_kernel_map_uses_large_pages(void)
{
    uint64_t kernel;
    const uint64_t *pde;

    reset_arena();
    kernel = make_kernel_map();
    pde = entry_at(kernel, KERN_BASE + 3 * LARGE_PAGE_SIZE + 0x1234, LEVEL_PD);
    CHECK(allocated == KERNEL_TABLES);
    CHECK(pde != NULL && (*pde & PTE_PS) != 0 && PTE_ADDR(*pde) == 3 * LARGE_PAGE_SIZE);
    CHECK(pde != NULL && (*pde & USER_RW) == (PTE_P | PTE_W));
    pde = entry_at(kernel, KERN_BASE + KERNEL_MAP_SIZE, LEVEL_PD);
    CHECK(pde != NULL && *pde == 0);
    CHECK((((const uint64_t *)kernel)[KERNEL_PML4_INDEX] & PTE_U) == 0);
}

static void test_kernel_map_reports_out_of_memory(void)
{
    // The caller makes the PML4; map_large_pages needs a PDPT and a PD.
    for (int limit = 0; limit < KERNEL_TABLES - 1; limit++) {
        uint64_t map;

        reset_arena();
        map = zeroed_frame();
        allocs_left = limit;
        CHECK(!map_large_pages(map, KERN_BASE, 0, KERNEL_MAP_SIZE, PTE_P | PTE_W));
    }
}

static void test_new_vm_shares_the_kernel_half(void)
{
    uint64_t kernel;
    uint64_t map;
    int mismatches = 0;

    reset_arena();
    kernel = make_kernel_map();
    map = new_vm(kernel);
    CHECK(map != 0 && allocated == KERNEL_TABLES + 1);
    for (int i = 0; map != 0 && i < TABLE_ENTRIES; i++) {
        uint64_t expected = i < KERNEL_PML4_INDEX ? 0 : ((const uint64_t *)kernel)[i];
        mismatches += ((const uint64_t *)map)[i] != expected;
    }
    CHECK(mismatches == 0);
    free_vm(map);
    CHECK(allocated == KERNEL_TABLES);

    allocs_left = 0;
    CHECK(new_vm(kernel) == 0);
    CHECK(allocated == KERNEL_TABLES);
}

static void test_setup_uvm_maps_the_image_and_stack_only(void)
{
    uint64_t kernel;
    uint64_t map = make_process(&kernel);

    CHECK(allocated == KERNEL_TABLES + PROCESS_FRAMES);
    CHECK(user_pages_are_clean(map));
    CHECK(user_byte(map, USER_BASE) != NULL);
    CHECK(user_byte(map, IMAGE_END - 1) != NULL);
    CHECK(user_byte(map, IMAGE_END) == NULL);
    CHECK(user_byte(map, USER_STACK_BOTTOM - 1) == NULL);
    CHECK(user_byte(map, USER_STACK_BOTTOM) != NULL);
    CHECK(user_byte(map, USER_END - 1) != NULL);
    CHECK(user_byte(map, USER_END) == NULL);
    CHECK(user_byte(map, USER_BASE - 1) == NULL);
}

static void test_largest_image_keeps_a_guard_page(void)
{
    uint64_t map;

    reset_arena();
    map = new_vm(make_kernel_map());
    CHECK(USER_BASE + USER_IMAGE_MAX == USER_STACK_BOTTOM - PAGE_SIZE);
    CHECK(setup_uvm(map, USER_IMAGE_MAX));
    CHECK(user_byte(map, USER_BASE + USER_IMAGE_MAX - 1) != NULL);
    CHECK(user_byte(map, USER_BASE + USER_IMAGE_MAX) == NULL);
    CHECK(user_byte(map, USER_STACK_BOTTOM) != NULL);
}

static void test_is_user_mapped_checks_every_page(void)
{
    uint64_t kernel;
    uint64_t map = make_process(&kernel);
    uint64_t empty = new_vm(kernel);

    CHECK(is_user_mapped(map, USER_BASE, IMAGE_PAGES * PAGE_SIZE));
    CHECK(is_user_mapped(map, USER_STACK_BOTTOM, USER_STACK_SIZE));
    CHECK(is_user_mapped(map, USER_END - 1, 1));
    CHECK(is_user_mapped(map, USER_END, 0));
    CHECK(!is_user_mapped(map, IMAGE_END - 1, 2));
    CHECK(!is_user_mapped(map, IMAGE_END, 1));
    CHECK(!is_user_mapped(map, USER_STACK_BOTTOM - 1, 2));
    CHECK(!is_user_mapped(map, USER_BASE, USER_END - USER_BASE));
    CHECK(!is_user_mapped(map, USER_BASE - 1, 1));
    CHECK(!is_user_mapped(map, USER_END - 1, 2));
    CHECK(!is_user_mapped(map, USER_END + 1, 0));
    CHECK(!is_user_mapped(map, USER_END - 1, UINT64_MAX));
    CHECK(!is_user_mapped(map, UINT64_MAX, 1));
    CHECK(!is_user_mapped(map, KERN_BASE, 1));
    CHECK(!is_user_mapped(map, 0, 1));
    CHECK(!is_user_mapped(empty, USER_BASE, 1));

    // A page the user may not touch is not user memory, even inside the window.
    *entry_at(map, USER_END - 1, LEVEL_PT) &= ~(uint64_t)PTE_U;
    CHECK(!is_user_mapped(map, USER_END - 1, 1));
    CHECK(is_user_mapped(map, USER_END - PAGE_SIZE - 1, 1));
}

static void test_copy_uvm_gives_the_child_private_copies(void)
{
    uint64_t kernel;
    uint64_t parent = make_process(&kernel);
    uint64_t child = new_vm(kernel);
    int before = allocated;

    *user_byte(parent, USER_BASE + PAGE_SIZE + 7) = PATTERN_A;
    *user_byte(parent, USER_END - 1) = PATTERN_B;
    CHECK(copy_uvm(child, parent));
    CHECK(allocated - before == PROCESS_FRAMES - 1);
    CHECK(same_user_memory(child, parent));
    CHECK(user_byte(child, USER_BASE) != user_byte(parent, USER_BASE));
    CHECK(user_byte(child, IMAGE_END) == NULL);
    CHECK(user_byte(child, USER_STACK_BOTTOM - 1) == NULL);

    *user_byte(child, USER_END - 1) = PATTERN_A;
    CHECK(*user_byte(parent, USER_END - 1) == PATTERN_B);
}

static void test_free_vm_returns_all_but_the_kernel_half(void)
{
    uint64_t kernel;
    uint64_t parent = make_process(&kernel);
    uint64_t child = new_vm(kernel);
    const uint64_t *pde;

    CHECK(copy_uvm(child, parent));
    free_vm(child);
    free_vm(parent);
    CHECK(allocated == KERNEL_TABLES);
    pde = entry_at(kernel, KERN_BASE + LARGE_PAGE_SIZE, LEVEL_PD);
    CHECK(pde != NULL && PTE_ADDR(*pde) == LARGE_PAGE_SIZE && (*pde & PTE_PS) != 0);
}

// Whatever setup_uvm or copy_uvm mapped before memory ran out is freed with
// the map, so a failed exec or fork leaks nothing.
static void test_running_out_of_memory_leaks_nothing(void)
{
    const int needed = PROCESS_FRAMES - 1;

    for (int limit = 0; limit <= needed; limit++) {
        uint64_t kernel;
        uint64_t map;

        reset_arena();
        kernel = make_kernel_map();
        map = new_vm(kernel);
        allocs_left = limit;
        CHECK(setup_uvm(map, IMAGE_SIZE) == (limit == needed));
        allocs_left = NO_LIMIT;
        free_vm(map);
        CHECK(allocated == KERNEL_TABLES);
    }
    for (int limit = 0; limit <= needed; limit++) {
        uint64_t kernel;
        uint64_t parent = make_process(&kernel);
        uint64_t child = new_vm(kernel);

        allocs_left = limit;
        CHECK(copy_uvm(child, parent) == (limit == needed));
        allocs_left = NO_LIMIT;
        free_vm(child);
        CHECK(allocated == KERNEL_TABLES + PROCESS_FRAMES);
    }
}

int main(void)
{
    test_kernel_map_uses_large_pages();
    test_kernel_map_reports_out_of_memory();
    test_new_vm_shares_the_kernel_half();
    test_setup_uvm_maps_the_image_and_stack_only();
    test_largest_image_keeps_a_guard_page();
    test_is_user_mapped_checks_every_page();
    test_copy_uvm_gives_the_child_private_copies();
    test_free_vm_returns_all_but_the_kernel_half();
    test_running_out_of_memory_leaks_nothing();

    printf("test_vm: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
