/// @file
/// totalmem - print the amount of usable RAM.
#include <stdint.h>

#include "lib.h"

/// @brief totalmem: print usable RAM in MiB.
/// @return 0.
int main(void)
{
    printf("Total memory: %uMB\n", (uint64_t)get_total_memoryu());
    return 0;
}
