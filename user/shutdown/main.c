// shutdown - power the machine off. Every file write is already on the
// disk, so there is nothing to save first.
#include "lib.h"

int main(int argc, char *argv[])
{
    shutdownu();
    // Still here: the machine has no ACPI power-off jOS can use.
    dprintf(STDERR_FILENO, "%s: this machine cannot be powered off\n", argc > 0 ? argv[0] : "shutdown");
    return EXIT_FAILURE;
}
