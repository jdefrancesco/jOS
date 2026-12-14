// sh - the jOS shell. Runs programs from the root of the boot disk.
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "lib.h"

#define MAX_LINE 80

static const char * const kShellPrompt = "[jsh ]$ ";

static void cmd_help(void)
{
    printf("Built-ins: help, exit. Anything else runs the program of that\n");
    printf("name from the boot disk; try 'ls' to see what is there.\n");
}

// Read one line with echo and backspace editing. Always NUL-terminated.
static size_t read_line(char *buffer, size_t max)
{
    char ch[2] = { 0 };
    size_t len = 0;

    while (true) {
        ch[0] = (char)keyboard_readu();

        if (ch[0] == '\n') {
            printf("%s", ch);
            break;
        }
        else if (ch[0] == '\b') {
            if (len > 0) {
                len--;
                printf("%s", ch);
            }
        }
        else if (len < max) {
            buffer[len++] = ch[0];
            printf("%s", ch);
        }
    }

    buffer[len] = '\0';
    return len;
}

// Strip leading and trailing spaces in place.
static char *trim(char *s)
{
    size_t len;

    while (*s == ' ') {
        s++;
    }
    len = strlen(s);
    while (len > 0 && s[len - 1] == ' ') {
        s[--len] = '\0';
    }
    return s;
}

static void run_program(const char *name)
{
    int fd = openu(name);
    int pid;

    if (fd < 0) {
        printf("[ERROR] %s: command not found\n", name);
        return;
    }
    closeu(fd);

    pid = forku();
    if (pid < 0) {
        printf("[ERROR] fork failed\n");
        return;
    }
    if (pid == 0) {
        execu(name);
        printf("[ERROR] %s: cannot execute\n", name);
        exitu();
    }
    waitu(pid);
}

int main(void)
{
    char buffer[MAX_LINE + 1];

    while (true) {
        char *cmd;

        printf("%s", kShellPrompt);
        read_line(buffer, MAX_LINE);
        cmd = trim(buffer);

        if (cmd[0] == '\0') {
            continue;
        }
        if (strcmp(cmd, "exit") == 0) {
            break;
        }
        if (strcmp(cmd, "help") == 0) {
            cmd_help();
            continue;
        }
        run_program(cmd);
    }

    return 0;
}
