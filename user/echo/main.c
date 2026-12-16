/// @file
/// echo - print the arguments separated by single spaces.
#include "lib.h"

/// @brief echo [WORD]...
/// @param argc Number of arguments.
/// @param argv The program name, then the words to print.
/// @return 0.
int main(int argc, char *argv[])
{
    for (int i = 1; i < argc; i++) {
        printf(i + 1 < argc ? "%s " : "%s", argv[i]);
    }
    printf("\n");
    return 0;
}
