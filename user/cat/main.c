// cat - print the contents of each file named on the command line.
#include <stdbool.h>

#include "lib.h"

#define READ_SIZE 512

// Copy one file to the screen. Returns false if it could not be read.
static bool cat_file(const char *prog, const char *path)
{
    char buffer[READ_SIZE];
    int64_t count;
    int fd = openu(path);

    if (fd < 0) {
        printf("%s: %s: no such file\n", prog, path);
        return false;
    }
    while ((count = readu(fd, buffer, sizeof(buffer))) > 0) {
        writeu(buffer, (size_t)count);
    }
    closeu(fd);

    if (count < 0) {
        printf("%s: %s: read error\n", prog, path);
        return false;
    }
    return true;
}

int main(int argc, char *argv[])
{
    bool ok = true;

    if (argc < 2) {
        printf("usage: %s FILE...\n", argc > 0 ? argv[0] : "cat");
        return 1;
    }
    for (int i = 1; i < argc; i++) {
        ok = cat_file(argv[0], argv[i]) && ok;
    }
    return ok ? 0 : 1;
}
