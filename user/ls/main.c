/// @file
/// ls - list the root directory of the boot disk.
#include <stdint.h>

#include "lib.h"

#define NAME_COLUMN_WIDTH 14
#define ATTR_DIRECTORY 0x10

/// @brief Print name and pad it with spaces to width characters.
/// @param name Text to print.
/// @param width Column width; a longer name is not cut.
static void print_padded(const char *name, size_t width)
{
    printf("%s", name);
    for (size_t len = strlen(name); len < width; len++) {
        printf(" ");
    }
}

/// @brief ls: print each entry's name and size, then a count.
/// @return 0, or EXIT_FAILURE if the disk cannot be read.
int main(void)
{
    struct dirent_t entry;
    int count = 0;
    int cursor;

    printf("NAME          SIZE\n");
    for (cursor = readdiru(0, &entry); cursor > 0; cursor = readdiru(cursor, &entry)) {
        print_padded(entry.name, NAME_COLUMN_WIDTH);
        if (entry.attributes & ATTR_DIRECTORY) {
            printf("<DIR>\n");
        } else {
            printf("%u\n", (uint64_t)entry.size);
        }
        count++;
    }
    if (cursor < 0) {
        printf("ls: error reading the disk\n");
        return EXIT_FAILURE;
    }
    printf("%d file(s)\n", (int64_t)count);
    return 0;
}
