// totalmem - print the amount of usable RAM.
#include <stdint.h>

#include "lib.h"

int main(void)
{
    printf("Total memory: %uMB\n", (uint64_t)get_total_memoryu());
    return 0;
}
