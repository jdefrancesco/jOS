// clear - clear the screen. The console clears itself when it is sent a
// form feed, so this only writes one; `clear > FILE` stores it instead.
#include "lib.h"

int main(void)
{
    return writeu(STDOUT_FILENO, CLEAR_SCREEN, 1) == 1 ? EXIT_SUCCESS : EXIT_FAILURE;
}
