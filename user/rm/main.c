/// @file
/// rm - remove each file named on the command line.
#include <stdbool.h>

#include "lib.h"

/// @brief rm FILE...
/// @param argc Number of arguments.
/// @param argv The program name, then the files to remove.
/// @return EXIT_SUCCESS if every file was removed, else EXIT_FAILURE.
int main(int argc, char *argv[])
{
    bool ok = true;

    if (argc < 2) {
        dprintf(STDERR_FILENO, "usage: %s FILE...\n", argc > 0 ? argv[0] : "rm");
        return EXIT_FAILURE;
    }
    for (int i = 1; i < argc; i++) {
        // Fails for a missing file, and for one a process has open.
        if (removeu(argv[i]) < 0) {
            dprintf(STDERR_FILENO, "%s: %s: cannot remove\n", argv[0], argv[i]);
            ok = false;
        }
    }
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
