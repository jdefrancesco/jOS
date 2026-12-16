#ifndef _KLIB_H
#define _KLIB_H

/// @file
/// @brief Kernel library: intrusive linked lists (klib.c) and memory
///        primitives (klib_asm.asm).

#include <stdint.h>
#include <stdbool.h>

struct list_t {
    struct list_t *next;
};

struct head_list_t {
    struct list_t *next;
    struct list_t *tail;
};

// Linked list functions
/// @brief Append item to the end of list.
/// @param list List to add to.
/// @param[in,out] item Item on no list; its next pointer is overwritten.
void append_list_tail(struct head_list_t *list, struct list_t *item);
/// @brief Remove the first item of list.
/// @param list List to take from.
/// @return The item, or NULL if list is empty.
struct list_t *remove_list_head(struct head_list_t *list);
/// @brief Remove the first process on list whose wait field is wait.
/// @param list List whose items are struct process_t.
/// @param wait Wait channel (or, on the kill list, PID) to match.
/// @return The process, or NULL if none matches.
struct list_t* remove_list(struct head_list_t *list, int wait);
/// @brief Is list empty?
/// @param list List to check.
/// @return true if it holds no items.
bool is_list_empty(struct head_list_t *list);

// Memory load/store/compare primitives.
/// @brief Fill size bytes at buff with c (klib_asm.asm).
/// @param[out] buff Memory to fill.
/// @param c Byte value.
/// @param size Number of bytes.
void memset(void *buff, char c, int size);
/// @brief Copy size bytes from src to dst; they may overlap (klib_asm.asm).
/// @param[out] dst Destination.
/// @param src Source.
/// @param size Number of bytes.
void memmove(void *dst, void *src, int size);
/// @brief Copy size bytes from src to dst (klib_asm.asm, the same code as
///        memmove, so overlap is fine).
/// @param[out] dst Destination.
/// @param src Source.
/// @param size Number of bytes.
void memcpy(void *dst, void *src, int size);
/// @brief Compare size bytes (klib_asm.asm).
/// @param s1 First buffer.
/// @param s2 Second buffer.
/// @param size Number of bytes.
/// @return 0 if they are equal, 1 if not; not an ordering.
int memcmp(void *s1, void *s2, int size);

// Port I/O.
#include "io.h"

#endif
