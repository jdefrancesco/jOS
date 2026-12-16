/// @file
/// @brief Kernel assertion failures.
#include "debug.h"
#include "print.h"

/// @brief Report a failed ASSERT and halt the kernel. Never returns.
/// @param file Source file of the assertion.
/// @param line Line of the assertion.
void error_check(char *file, uint64_t line) 
{
    printk("[FATAL] Assertion Failed [%s:%u]", file, line);
    for(;;) {}
}