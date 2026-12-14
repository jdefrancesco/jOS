// cat - copy each file named on the command line to standard output.
#include <stdbool.h>

#include "lib.h"

#define READ_SIZE 512

// Copy one file to standard output. Returns false if it could not be read
// or written; errors go to standard error, so they are seen even when the
// output goes to a file.
static bool cat_file(const char *prog, const char *path)
{
    char buffer[READ_SIZE];
    int64_t count = 0;
    bool written = true;
    int fd = openu(path);

    if (fd < 0) {
        dprintf(STDERR_FILENO, "%s: %s: no such file\n", prog, path);
        return false;
    }
    while (written && (count = readu(fd, buffer, sizeof(buffer))) > 0) {
        written = writeu(STDOUT_FILENO, buffer, (uint32_t)count) == count;
    }
    closeu(fd);

    if (!written) {
        dprintf(STDERR_FILENO, "%s: write error\n", prog);
        return false;
    }
    if (count < 0) {
        dprintf(STDERR_FILENO, "%s: %s: read error\n", prog, path);
        return false;
    }
    return true;
}

int main(int argc, char *argv[])
{
    bool ok = true;

    if (argc < 2) {
        dprintf(STDERR_FILENO, "usage: %s FILE...\n", argc > 0 ? argv[0] : "cat");
        return 1;
    }
    for (int i = 1; i < argc; i++) {
        ok = cat_file(argv[0], argv[i]) && ok;
    }
    return ok ? 0 : 1;
}
