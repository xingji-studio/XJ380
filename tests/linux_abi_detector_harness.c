// SPDX-License-Identifier: Apache-2.0
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <utime.h>
#include <unistd.h>

struct item { char *name; long nr; };
struct list { struct item *v; size_t n, cap; };
#include "detector_tables.inc"
static char temp_probe_path[4096];
static char probe_detail[160];
#include "linux_abi_fs_contracts.h"
#include "detector_paths.inc"

int main(int argc, char **argv)
{
    if (argc == 4 && (!strcmp(argv[1], "contract") || !strcmp(argv[1], "path")))
    {
        snprintf(temp_probe_path, sizeof(temp_probe_path), "detector-fixture-XXXXXX");
        int fixture = mkstemp(temp_probe_path);
        if (fixture < 0) return 2;
        close(fixture);
        long result = !strcmp(argv[1], "path") ? test_path_syscall(argv[2], strtol(argv[3], NULL, 10)) :
                                               test_file_contracts(argv[2], strtol(argv[3], NULL, 10));
        int error = errno;
        unlink(temp_probe_path);
        printf("result=%ld errno=%d detail=%s\n", result, error, probe_detail);
        return result ? 1 : 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "table"))
    {
        struct list calls = {0};
        int result = load_syscalls(&calls, argv[2]);
        if (!result && argc == 4) filter_filesystem_syscalls(&calls);
        if (!result) result = export_syscalls(&calls, "export.txt");
        free_syscalls(&calls);
        return result ? 1 : 0;
    }
    return 2;
}
