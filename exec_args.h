#ifndef _EXEC_ARGS_H_
#define _EXEC_ARGS_H_

/// @file
/// Program arguments for exec(): copied into kernel memory before the old
/// user image is wiped, then laid out on the new program's stack so that
/// main(argc, argv) finds them. Dependency-free so the host tests can use it.

#include <stdint.h>
#include <stdbool.h>

// Limits on what exec() accepts. Keep in sync with lib/lib.h.
#define EXEC_MAX_ARGS 16
#define EXEC_ARG_BYTES 256 // all the strings together, NULs included

// Upper bound on the stack space exec_args_layout() uses: the strings, an
// argv array of EXEC_MAX_ARGS + 1 pointers, and alignment padding.
#define EXEC_ARGS_STACK_MAX 512

struct exec_args_t {
    uint32_t argc;
    uint32_t size;                // bytes of strings in use
    char strings[EXEC_ARG_BYTES]; // the arguments, each NUL-terminated
};

/// @brief Empty an argument list.
/// @param[out] args List to reset.
void exec_args_init(struct exec_args_t *args);

/// @brief Append a copy of arg.
/// @param[in,out] args List to append to.
/// @param arg NUL-terminated argument.
/// @return false, leaving args unchanged, if that would exceed
///         EXEC_MAX_ARGS or EXEC_ARG_BYTES.
bool exec_args_push(struct exec_args_t *args, const char *arg);

/// @brief Write the strings and a NULL-terminated argv array just below the
///        top of a user stack.
///
/// Uses at most EXEC_ARGS_STACK_MAX bytes of the stack.
/// @param args Arguments to lay out.
/// @param stack_top Where the kernel can write that stack right now.
/// @param stack_top_va The user address of the same byte.
/// @param[out] argv_va argv's user address.
/// @return The stack pointer the program should start with: 16-byte
///         aligned and below everything written.
uint64_t exec_args_layout(const struct exec_args_t *args, uint8_t *stack_top,
                          uint64_t stack_top_va, uint64_t *argv_va);

#endif
