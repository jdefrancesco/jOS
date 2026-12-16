/// @file
/// init - PID 1. Starts the shell and starts a new one whenever it exits.
#include "lib.h"

#define SHELL_PATH "sh"
#define RETRY_TICKS 100

/// @brief init: run the shell, again and again. Never returns.
/// @return Never returns; the kernel stops if init exits.
int main(void)
{
    char shell[] = SHELL_PATH;
    char *const argv[] = { shell, NULL };

    while (1) {
        int pid = forku();

        if (pid == 0) {
            execu(SHELL_PATH, argv);
            printf("init: cannot run %s\n", SHELL_PATH);
            exitu(EXIT_FAILURE);
        }
        if (pid < 0) {
            printf("init: fork failed\n");
            sleepu(RETRY_TICKS);
            continue;
        }
        waitu(pid, NULL);
    }
    return 0;
}
