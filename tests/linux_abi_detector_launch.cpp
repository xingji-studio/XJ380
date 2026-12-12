// SPDX-License-Identifier: Apache-2.0
// Native launcher installed as login only in a disposable diagnostic image.
#include <libsys.h>
#include <fcntl.h>

using Word = unsigned long long;
static long call(Word number, Word a = 0, Word b = 0, Word c = 0, Word d = 0)
{
    register Word fourth asm("r10") = d;
    asm volatile("syscall" : "+a"(number) : "D"(a), "S"(b), "d"(c), "r"(fourth)
                 : "rcx", "r11", "cc", "memory");
    return long(number);
}

static void text(const char *value)
{
    call(XAPI_OUTPUT_SERIAL, Word(value));
}

extern "C" [[noreturn]] void _start()
{
    long child = call(SYS_FORK);
    if (child == 0)
    {
        long fd = call(SYS_OPEN, Word("/apps/abi/report.json"), O_CREAT | O_RDWR | O_TRUNC, 0600);
        if (fd >= 0 && call(33, fd, 1) == 1 && call(33, fd, 2) == 2)
        {
            const char *arguments[] = {"/apps/abi/detector", "--fs", "--json", "--syscalls",
                                       "/apps/abi/syscalls.txt", "--summary", "/apps/abi/summary.md", nullptr};
            const char *environment[] = {nullptr};
            call(SYS_EXECVE, Word(arguments[0]), Word(arguments), Word(environment));
        }
        text("LINUX_ABI_LAUNCH FAIL exec\n");
        call(SYS_EXIT, 127);
    }
    int status = -1;
    if (child <= 0 || call(61, child, Word(&status), 0) != child)
    {
        text("LINUX_ABI_LAUNCH FAIL child\n");
    }
    else
    {
        char status_text[] = "LINUX_ABI_CHILD_STATUS 00000000\n";
        const char digits[] = "0123456789abcdef";
        for (unsigned index = 0; index < 8; ++index)
            status_text[23 + index] = digits[(unsigned(status) >> (28 - index * 4)) & 15];
        text(status_text);
        long fd = call(SYS_OPEN, Word("/apps/abi/report.json"), O_RDONLY);
        if (fd < 0) text("LINUX_ABI_LAUNCH FAIL report\n");
        else
        {
            call(SYS_FSYNC, fd);
            text("LINUX_ABI_JSON_BEGIN\n");
            char data[257];
            long bytes;
            while ((bytes = call(SYS_READ, fd, Word(data), 256)) > 0)
            {
                data[bytes] = 0;
                text(data);
                // The serial logger has a bounded queue; let UART drain before
                // publishing the next fragment of the machine-readable report.
                call(XAPI_SLEEP, 100);
            }
            text("\nLINUX_ABI_JSON_END\n");
            call(SYS_CLOSE, fd);
            text(bytes < 0 ? "LINUX_ABI_LAUNCH FAIL read\n" :
                 status ? "LINUX_ABI_LAUNCH FAIL child status\n" : "LINUX_ABI_LAUNCH DONE\n");
        }
    }
    for (;;) call(XAPI_SLEEP, 100);
}
