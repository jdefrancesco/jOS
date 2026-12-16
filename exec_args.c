/// @file
/// @brief Program arguments for exec(); the API is documented in
///        exec_args.h.
#include "exec_args.h"

#define WORD_SIZE sizeof(uint64_t)
// The SysV ABI wants rsp 16-byte aligned before a call, and start (in
// user/start.asm) calls main straight away.
#define STACK_ALIGN 16

/// @brief Copy size bytes from src to dst.
/// @param[out] dst Destination; must not overlap src.
/// @param src Source.
/// @param size Number of bytes.
static void copy_bytes(uint8_t *dst, const void *src, uint32_t size)
{
    const uint8_t *from = src;

    for (uint32_t i = 0; i < size; i++) {
        dst[i] = from[i];
    }
}

/// @brief Round value down to a multiple of align.
/// @param value Value to round.
/// @param align A power of two.
/// @return The rounded value.
static uint64_t align_down(uint64_t value, uint64_t align)
{
    return value & ~(align - 1);
}

void exec_args_init(struct exec_args_t *args)
{
    args->argc = 0;
    args->size = 0;
}

bool exec_args_push(struct exec_args_t *args, const char *arg)
{
    uint32_t room = EXEC_ARG_BYTES - args->size;
    uint32_t len = 0;

    if (args->argc >= EXEC_MAX_ARGS) {
        return false;
    }
    while (len < room && arg[len] != '\0') {
        len++;
    }
    if (len == room) { // no space left for the NUL
        return false;
    }

    copy_bytes((uint8_t *)args->strings + args->size, arg, len + 1);
    args->size += len + 1;
    args->argc++;
    return true;
}

uint64_t exec_args_layout(const struct exec_args_t *args, uint8_t *stack_top,
                          uint64_t stack_top_va, uint64_t *argv_va)
{
    // From the top down: the strings, then argv[0..argc] (word aligned),
    // then padding to the aligned stack pointer.
    uint64_t strings_va = stack_top_va - args->size;
    uint64_t vector_va = align_down(strings_va, WORD_SIZE) - (args->argc + 1) * WORD_SIZE;
    uint8_t *vector = stack_top - (stack_top_va - vector_va);
    uint32_t offset = 0;

    copy_bytes(stack_top - args->size, args->strings, args->size);
    for (uint32_t i = 0; i <= args->argc; i++) {
        uint64_t arg_va = 0; // argv[argc] is NULL

        if (i < args->argc) {
            arg_va = strings_va + offset;
            while (args->strings[offset] != '\0') {
                offset++;
            }
            offset++;
        }
        copy_bytes(vector + i * WORD_SIZE, &arg_va, WORD_SIZE);
    }

    *argv_va = vector_va;
    return align_down(vector_va, STACK_ALIGN);
}
