// Host-side unit tests for exec_args.c (argument copying and the initial
// user stack layout). Built and run by `make test`.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../exec_args.h"

#define STACK_SIZE 4096
#define GUARD_SIZE 64
#define GUARD_BYTE 0xAA
#define STACK_TOP_VA 0x600000ULL // a user stack top, as in the kernel
#define STACK_ALIGN 16

static int failures;
static int checks;

#define CHECK(cond) do {                                                \
    checks++;                                                           \
    if (!(cond)) {                                                      \
        failures++;                                                     \
        fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                                   \
} while (0)

// A fake user stack with guard bytes above its top.
static uint8_t memory[STACK_SIZE + GUARD_SIZE] __attribute__((aligned(STACK_ALIGN)));
static uint8_t *const stack_top = memory + STACK_SIZE;

static void reset_memory(void)
{
    memset(memory, GUARD_BYTE, sizeof(memory));
}

// Translate a user address inside the fake stack to a host pointer.
static uint8_t *host(uint64_t va)
{
    return stack_top - (STACK_TOP_VA - va);
}

// True if every byte in [from, to) still holds value.
static int all_bytes_are(const uint8_t *from, const uint8_t *to, uint8_t value)
{
    for (const uint8_t *p = from; p < to; p++) {
        if (*p != value) {
            return 0;
        }
    }
    return 1;
}

static uint64_t read_u64(uint64_t va)
{
    uint64_t value;
    memcpy(&value, host(va), sizeof(value));
    return value;
}

static struct exec_args_t make_args(const char *const *argv, int count)
{
    struct exec_args_t args;

    exec_args_init(&args);
    for (int i = 0; i < count; i++) {
        CHECK(exec_args_push(&args, argv[i]));
    }
    return args;
}

static void test_push_copies_strings(void)
{
    const char *argv[] = { "echo", "hi", "" };
    struct exec_args_t args = make_args(argv, 3);

    CHECK(args.argc == 3);
    CHECK(args.size == 9);
    CHECK(memcmp(args.strings, "echo\0hi\0", 9) == 0);
}

static void test_push_rejects_too_many_args(void)
{
    struct exec_args_t args;

    exec_args_init(&args);
    for (int i = 0; i < EXEC_MAX_ARGS; i++) {
        CHECK(exec_args_push(&args, "a"));
    }
    CHECK(!exec_args_push(&args, "a"));
    CHECK(args.argc == EXEC_MAX_ARGS);
    CHECK(args.size == EXEC_MAX_ARGS * 2);
}

static void test_push_rejects_too_many_bytes(void)
{
    char longest[EXEC_ARG_BYTES];
    char too_long[EXEC_ARG_BYTES + 1];
    struct exec_args_t args;

    memset(longest, 'x', sizeof(longest) - 1);
    longest[sizeof(longest) - 1] = '\0';
    memset(too_long, 'y', sizeof(too_long) - 1);
    too_long[sizeof(too_long) - 1] = '\0';

    exec_args_init(&args);
    CHECK(!exec_args_push(&args, too_long));
    CHECK(args.argc == 0 && args.size == 0);

    CHECK(exec_args_push(&args, longest)); // exactly fills the buffer
    CHECK(args.size == EXEC_ARG_BYTES);
    CHECK(!exec_args_push(&args, "")); // no room even for a NUL
    CHECK(args.argc == 1);
}

static void test_layout_without_args(void)
{
    struct exec_args_t args = make_args(NULL, 0);
    uint64_t argv_va = 0;
    uint64_t sp;

    reset_memory();
    sp = exec_args_layout(&args, stack_top, STACK_TOP_VA, &argv_va);

    CHECK(sp % STACK_ALIGN == 0);
    CHECK(sp <= argv_va && argv_va < STACK_TOP_VA);
    CHECK(read_u64(argv_va) == 0);
}

static void test_layout_places_argv_and_strings(void)
{
    const char *argv[] = { "echo", "hello", "jOS" };
    struct exec_args_t args = make_args(argv, 3);
    uint64_t argv_va = 0;
    uint64_t sp;

    reset_memory();
    sp = exec_args_layout(&args, stack_top, STACK_TOP_VA, &argv_va);

    CHECK(sp % STACK_ALIGN == 0);
    CHECK(argv_va % sizeof(uint64_t) == 0);
    CHECK(sp <= argv_va);
    for (int i = 0; i < 3; i++) {
        uint64_t arg_va = read_u64(argv_va + (uint64_t)i * sizeof(uint64_t));
        CHECK(arg_va > argv_va && arg_va < STACK_TOP_VA);
        CHECK(strcmp((const char *)host(arg_va), argv[i]) == 0);
    }
    CHECK(read_u64(argv_va + 3 * sizeof(uint64_t)) == 0);
}

static void test_layout_stays_between_sp_and_top(void)
{
    const char *argv[] = { "cat", "motd.txt" };
    struct exec_args_t args = make_args(argv, 2);
    uint64_t argv_va = 0;
    uint64_t sp;

    reset_memory();
    sp = exec_args_layout(&args, stack_top, STACK_TOP_VA, &argv_va);

    CHECK(all_bytes_are(memory, host(sp), GUARD_BYTE));                  // below sp
    CHECK(all_bytes_are(stack_top, memory + sizeof(memory), GUARD_BYTE)); // above top
}

static void test_layout_fits_the_documented_maximum(void)
{
    char arg[EXEC_ARG_BYTES / EXEC_MAX_ARGS];
    struct exec_args_t args;
    uint64_t argv_va = 0;
    uint64_t sp;

    memset(arg, 'z', sizeof(arg) - 1);
    arg[sizeof(arg) - 1] = '\0';
    exec_args_init(&args);
    for (int i = 0; i < EXEC_MAX_ARGS; i++) {
        CHECK(exec_args_push(&args, arg));
    }
    CHECK(args.size == EXEC_ARG_BYTES);

    reset_memory();
    sp = exec_args_layout(&args, stack_top, STACK_TOP_VA, &argv_va);
    CHECK(STACK_TOP_VA - sp <= EXEC_ARGS_STACK_MAX);
    CHECK(read_u64(argv_va + EXEC_MAX_ARGS * sizeof(uint64_t)) == 0);
}

int main(void)
{
    test_push_copies_strings();
    test_push_rejects_too_many_args();
    test_push_rejects_too_many_bytes();
    test_layout_without_args();
    test_layout_places_argv_and_strings();
    test_layout_stays_between_sp_and_top();
    test_layout_fits_the_documented_maximum();

    printf("test_exec_args: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
