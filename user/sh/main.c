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
    printf("name from the boot disk with the words after it as arguments,\n");
    printf("e.g. 'cat motd.txt'; try 'ls' to see what is there.\n");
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

// Split line into space-separated words in place, filling argv (which holds
// MAX_ARGS + 1 entries) and ending it with NULL. Returns the word count, or
// -1 if there are more than MAX_ARGS words.
static int split_args(char *line, char *argv[])
{
    int argc = 0;

    while (true) {
        while (*line == ' ') {
            line++;
        }
        if (*line == '\0') {
            break;
        }
        if (argc == MAX_ARGS) {
            return -1;
        }
        argv[argc++] = line;
        while (*line != ' ' && *line != '\0') {
            line++;
        }
        if (*line == ' ') {
            *line++ = '\0';
        }
    }
    argv[argc] = NULL;
    return argc;
}

static void run_program(char *argv[])
{
    int fd = openu(argv[0]);
    int pid;

    if (fd < 0) {
        printf("[ERROR] %s: command not found\n", argv[0]);
        return;
    }
    closeu(fd);

    pid = forku();
    if (pid < 0) {
        printf("[ERROR] fork failed\n");
        return;
    }
    if (pid == 0) {
        execu(argv[0], argv);
        printf("[ERROR] %s: cannot execute\n", argv[0]);
        exitu();
    }
    waitu(pid);
}

int main(void)
{
    char buffer[MAX_LINE + 1];
    char *argv[MAX_ARGS + 1];

    while (true) {
        int argc;

        printf("%s", kShellPrompt);
        read_line(buffer, MAX_LINE);
        argc = split_args(buffer, argv);

        if (argc < 0) {
            printf("[ERROR] too many arguments (max %d)\n", (int64_t)MAX_ARGS);
            continue;
        }
        if (argc == 0) {
            continue;
        }
        if (strcmp(argv[0], "exit") == 0) {
            break;
        }
        if (strcmp(argv[0], "help") == 0) {
            cmd_help();
            continue;
        }
        run_program(argv);
    }

    return 0;
}
