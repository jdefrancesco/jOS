/// @file
/// ps - list processes: PID, parent PID, state and name.
///   S is R (running or ready), S (sleeping), Z (exited, not yet reaped).
#include "lib.h"

#define COLUMN_WIDTH 6

/// @brief Count the characters value takes in decimal.
/// @param value Number to measure.
/// @return Its width, the '-' of a negative value included.
static int decimal_width(int value)
{
    int width = value < 0 ? 2 : 1;
    uint32_t magnitude = value < 0 ? 0u - (uint32_t)value : (uint32_t)value;

    while (magnitude >= 10) {
        magnitude /= 10;
        width++;
    }
    return width;
}

/// @brief Print a PID in a column COLUMN_WIDTH characters wide.
/// @param value PID to print, or NO_PARENT, printed as '-'.
static void print_column(int value)
{
    int width = 1;

    if (value == NO_PARENT) {
        printf("-");
    } else {
        printf("%d", (int64_t)value);
        width = decimal_width(value);
    }
    for (; width < COLUMN_WIDTH; width++) {
        printf(" ");
    }
}

/// @brief ps: print one line per process.
/// @return 0.
int main(void)
{
    struct procinfo_t info;
    char state[2] = { 0 };

    printf("PID   PPID  S NAME\n");
    for (int cursor = procinfou(0, &info); cursor > 0; cursor = procinfou(cursor, &info)) {
        print_column(info.pid);
        print_column(info.parent);
        state[0] = info.state;
        printf("%s %s\n", state, info.name);
    }
    return 0;
}
