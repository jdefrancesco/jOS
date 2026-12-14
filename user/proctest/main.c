// proctest - exercises the process life cycle for the end-to-end tests.
//  1. Waiting on a process that is not our child fails instead of hanging.
//  2. A child that outlives its parent is still reaped when it exits.
#include "lib.h"

#define INIT_PID 1
#define ORPHAN_TICKS 10

int main(void)
{
    int pid;

    printf("wait init: %d\n", (int64_t)waitu(INIT_PID));

    pid = forku();
    if (pid == 0) {
        // Outlive the parent, then exit with nobody left to wait for us.
        sleepu(ORPHAN_TICKS);
        return 0;
    }
    printf("fork: %s\n", pid > 0 ? "ok" : "failed");
    return 0;
}
