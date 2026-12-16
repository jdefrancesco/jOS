/// @file
/// proctest - exercises the process life cycle for the end-to-end tests.
///  1. exec rejects argument lists the kernel cannot accept, and we keep
///     running (a wrongly accepted one would replace us with echo).
///  2. A child's exit status reaches its parent (the child exits with its
///     own getpid(), checking that too), and a bad status pointer fails
///     without losing the child.
///  3. Waiting on a process that is not our child fails instead of hanging.
///  4. A child that outlives its parent is still reaped when it exits.
/// "proctest fault" instead reports the exit status of a child killed by a
/// page fault.
#include "lib.h"

#define INIT_PID 1
#define ORPHAN_TICKS 10
#define TARGET "echo"
#define KERNEL_ADDRESS 0xffff800000200000ULL // not user memory
#define LONG_ARG_LEN (MAX_ARG_BYTES / 2)
#define FAULT_ARG "fault"

/// @brief Print what execu() returns for too many arguments, too long
///        arguments, a bad argv and a bad argument (-1 each time).
static void check_exec_rejects_bad_args(void)
{
    char name[] = TARGET;
    char long_arg[LONG_ARG_LEN + 1];
    char *too_many[MAX_ARGS + 2];
    char *too_long[] = { long_arg, long_arg, NULL };
    char *bad_arg[] = { name, (char *)KERNEL_ADDRESS, NULL };

    for (int i = 0; i <= MAX_ARGS; i++) {
        too_many[i] = name;
    }
    too_many[MAX_ARGS + 1] = NULL;
    memset(long_arg, 'x', LONG_ARG_LEN);
    long_arg[LONG_ARG_LEN] = '\0';

    printf("exec too many args: %d\n", (int64_t)execu(TARGET, too_many));
    printf("exec args too long: %d\n", (int64_t)execu(TARGET, too_long));
    printf("exec bad argv: %d\n", (int64_t)execu(TARGET, (char *const *)KERNEL_ADDRESS));
    printf("exec bad arg: %d\n", (int64_t)execu(TARGET, bad_arg));
}

/// @brief Check that a child's exit status reaches its parent, and that a
///        bad status pointer fails without losing the child.
static void check_exit_status(void)
{
    int status = -1;
    int pid = forku();
    int ok;

    if (pid == 0) {
        exitu(getpidu());
    }
    ok = pid > 0 && getpidu() != pid && waitu(pid, &status) == pid && status == pid;
    printf("exit status: %s\n", ok ? "ok" : "bad");

    pid = forku();
    if (pid == 0) {
        exitu(EXIT_SUCCESS);
    }
    ok = pid > 0 && waitu(pid, (int *)KERNEL_ADDRESS) == -1 && waitu(pid, NULL) == pid;
    printf("wait bad status: %s\n", ok ? "ok" : "bad");
}

/// @brief Print the exit status of a child killed by a page fault.
static void report_fault_status(void)
{
    int status = -1;
    int pid = forku();

    if (pid == 0) {
        *(volatile int *)KERNEL_ADDRESS = 0; // not ours: page fault
        exitu(EXIT_SUCCESS);
    }
    waitu(pid, &status);
    printf("fault status: %d\n", (int64_t)status);
}

/// @brief proctest [fault]: run the checks, or with "fault" report a page
///        fault's exit status.
/// @param argc Number of arguments.
/// @param argv The program name, then optionally FAULT_ARG.
/// @return 0; the results are in the output.
int main(int argc, char *argv[])
{
    int pid;

    if (argc > 1 && strcmp(argv[1], FAULT_ARG) == 0) {
        report_fault_status();
        return 0;
    }
    check_exec_rejects_bad_args();
    check_exit_status();

    printf("wait init: %d\n", (int64_t)waitu(INIT_PID, NULL));

    pid = forku();
    if (pid == 0) {
        // Outlive the parent, then exit with nobody left to wait for us.
        sleepu(ORPHAN_TICKS);
        return 0;
    }
    printf("fork: %s\n", pid > 0 ? "ok" : "failed");
    return 0;
}
