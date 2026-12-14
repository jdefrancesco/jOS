// sh - the jOS shell. Runs programs from the root of the boot disk.
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "lib.h"

#define MAX_LINE 80
// Exit statuses for commands the shell could not run (POSIX conventions).
#define STATUS_CANNOT_EXECUTE 126
#define STATUS_NOT_FOUND 127
#define STATUS_ERROR 1 // fork failed, too many arguments
// Longest int in decimal: sign, 10 digits and the NUL.
#define INT_TEXT_LEN 12
// An argument that is replaced by the last command's exit status.
#define LAST_STATUS_ARG "$?"

static const char * const kShellPrompt = "[jsh ]$ ";

static void cmd_help(void)
{
    printf("Built-ins: help, exit. Anything else runs the program of that\n");
    printf("name from the boot disk with the words after it as arguments,\n");
    printf("e.g. 'cat motd.txt'; try 'ls' to see what is there. $? is the\n");
    printf("exit status of the last command.\n");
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

// Write value in decimal to text, which holds INT_TEXT_LEN bytes.
static void format_int(int value, char *text)
{
    char digits[INT_TEXT_LEN];
    int count = 0;
    // Negate as unsigned so INT_MIN works too.
    uint32_t magnitude = value < 0 ? 0u - (uint32_t)value : (uint32_t)value;

    do {
        digits[count++] = (char)('0' + magnitude % 10);
        magnitude /= 10;
    } while (magnitude != 0);

    if (value < 0) {
        *text++ = '-';
    }
    while (count > 0) {
        *text++ = digits[--count];
    }
    *text = '\0';
}

// Replace every "$?" argument with status_text.
static void expand_status(char *argv[], char *status_text)
{
    for (int i = 0; argv[i] != NULL; i++) {
        if (strcmp(argv[i], LAST_STATUS_ARG) == 0) {
            argv[i] = status_text;
        }
    }
}

// Run argv[0] from the disk and return its exit status.
static int run_program(char *argv[])
{
    int fd = openu(argv[0]);
    int status = 0;
    int pid;

    if (fd < 0) {
        printf("[ERROR] %s: command not found\n", argv[0]);
        return STATUS_NOT_FOUND;
    }
    closeu(fd);

    pid = forku();
    if (pid < 0) {
        printf("[ERROR] fork failed\n");
        return STATUS_ERROR;
    }
    if (pid == 0) {
        execu(argv[0], argv);
        printf("[ERROR] %s: cannot execute\n", argv[0]);
        exitu(STATUS_CANNOT_EXECUTE);
    }
    if (waitu(pid, &status) != pid) {
        printf("[ERROR] %s: lost track of the process\n", argv[0]);
        return STATUS_ERROR;
    }
    return status;
}

int main(void)
{
    char buffer[MAX_LINE + 1];
    char *argv[MAX_ARGS + 1];
    char status_text[INT_TEXT_LEN];
    int status = 0;

    while (true) {
        int argc;

        printf("%s", kShellPrompt);
        read_line(buffer, MAX_LINE);
        argc = split_args(buffer, argv);

        if (argc < 0) {
            printf("[ERROR] too many arguments (max %d)\n", (int64_t)MAX_ARGS);
            status = STATUS_ERROR;
            continue;
        }
        if (argc == 0) {
            continue;
        }
        format_int(status, status_text);
        expand_status(argv, status_text);
        if (strcmp(argv[0], "exit") == 0) {
            break;
        }
        if (strcmp(argv[0], "help") == 0) {
            cmd_help();
            status = 0;
            continue;
        }
        status = run_program(argv);
    }

    // Like other shells, exit with the status of the last command.
    return status;
}
