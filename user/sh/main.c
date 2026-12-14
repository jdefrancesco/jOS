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
// Starts "> FILE" or ">FILE", which sends a command's output to FILE.
#define REDIRECT_CHAR '>'

static const char * const kShellPrompt = "[jsh ]$ ";

static void cmd_help(void)
{
    printf("Built-ins: help, exit. Anything else runs the program of that\n");
    printf("name from the boot disk with the words after it as arguments,\n");
    printf("e.g. 'cat motd.txt'; try 'ls' to see what is there. $? is the\n");
    printf("exit status of the last command. 'echo hi > a.txt' sends the\n");
    printf("output to a.txt, replacing what it held; '> a.txt' alone empties\n");
    printf("it. 'rm a.txt' removes it.\n");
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

// Take "> FILE" or ">FILE" out of argv, setting *path to FILE, or to NULL
// if there is none. Returns false, after saying why, if it is malformed.
static bool take_redirect(char *argv[], char **path)
{
    int kept = 0;

    *path = NULL;
    for (int i = 0; argv[i] != NULL; i++) {
        char *word = argv[i];

        if (word[0] != REDIRECT_CHAR) {
            argv[kept++] = word;
            continue;
        }
        if (*path != NULL) {
            printf("[ERROR] only one > per command\n");
            return false;
        }
        // At the end of argv this is its NULL, which is checked next.
        *path = word[1] != '\0' ? word + 1 : argv[++i];
        if (*path == NULL) {
            printf("[ERROR] > needs a file name\n");
            return false;
        }
    }
    argv[kept] = NULL;
    return true;
}

// "> FILE" with no command: create FILE, or empty it.
static int empty_file(const char *path)
{
    int fd = createu(path);

    if (fd < 0) {
        printf("[ERROR] %s: cannot create\n", path);
        return STATUS_ERROR;
    }
    closeu(fd);
    return 0;
}

// In the child, before exec: make path its standard output. With that
// descriptor closed, createu() hands it out, as the lowest one free.
static bool redirect_output(const char *path)
{
    closeu(STDOUT_FILENO);
    if (createu(path) != STDOUT_FILENO) {
        dprintf(STDERR_FILENO, "[ERROR] %s: cannot create\n", path);
        return false;
    }
    return true;
}

// Run argv[0] from the disk, with its output in the file at path unless that
// is NULL, and return its exit status.
static int run_program(char *argv[], const char *path)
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
        if (path != NULL && !redirect_output(path)) {
            exitu(STATUS_ERROR);
        }
        execu(argv[0], argv);
        dprintf(STDERR_FILENO, "[ERROR] %s: cannot execute\n", argv[0]);
        exitu(STATUS_CANNOT_EXECUTE);
    }
    if (waitu(pid, &status) != pid) {
        printf("[ERROR] %s: lost track of the process\n", argv[0]);
        return STATUS_ERROR;
    }
    return status;
}

// Run one command that is not a built-in and return its exit status.
static int run_command(char *argv[])
{
    char *path;

    if (!take_redirect(argv, &path)) {
        return STATUS_ERROR;
    }
    if (argv[0] == NULL) {
        return empty_file(path);
    }
    return run_program(argv, path);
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
        // Built-ins ignore the rest of the line, a redirect included.
        status = run_command(argv);
    }

    // Like other shells, exit with the status of the last command.
    return status;
}
