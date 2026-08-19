#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(void)
{
    const char *path = "/root/mknodat-test.node";
    unlink(path);

    if (mknodat(AT_FDCWD, path, S_IFREG | 0600, 0) != 0)
    {
        fprintf(stderr, "mknodat failed: %s\n", strerror(errno));
        return 1;
    }

    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
    {
        fprintf(stderr, "mknodat created the wrong node type\n");
        return 2;
    }

    if (unlink(path) != 0)
    {
        fprintf(stderr, "unlink failed: %s\n", strerror(errno));
        return 3;
    }

    puts("mknodat syscall 259 passed");
    return 0;
}
