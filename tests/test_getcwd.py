# SPDX-License-Identifier: Apache-2.0
"""Exercise the real getcwd handler: counts, exact capacity and failed copies."""
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_elf_loader import function

ROOT = Path(__file__).resolve().parents[1]


class GetcwdTests(unittest.TestCase):
    def test_linux_raw_return_and_no_truncation(self):
        handler = function((ROOT / "OpenXJ380/kernel/syscall/sys.cpp").read_text(), "sys_(getcwd,")
        adapter = r'''
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#define unlikely(x) (x)
#define sys_(name, ...) uint64_t sys_##name(__VA_ARGS__)
#define SYSCALL_FAULT_(error) uint64_t(-int64_t(error))
struct Task { void *cwd; } task;
using tcb_t = Task *;
static size_t copied;
static bool missing, bad_user;
Task *get_current_task() { return &task; }
void *current_user_pagedir() { return nullptr; }
char *vfs_get_fullpath(void *) { return missing ? nullptr : strdup("/abc"); }
bool copy_to_user_pagedir(void *, void *dst, const void *src, size_t size)
{ copied = size; if (bad_user) return false; memcpy(dst, src, size); return true; }
'''
        cases = r'''
int main()
{
    char buffer[16]; memset(buffer, 'x', sizeof(buffer));
    assert(sys_getcwd(buffer, 5) == 5 && !strcmp(buffer, "/abc") && copied == 5);
    memset(buffer, 'x', sizeof(buffer)); copied = 0;
    assert(int64_t(sys_getcwd(buffer, 4)) == -ERANGE && !copied && buffer[0] == 'x');
    assert(int64_t(sys_getcwd(buffer, 0)) == -ERANGE && !copied);
    assert(int64_t(sys_getcwd(nullptr, 5)) == -EFAULT);
    assert(sys_getcwd(buffer, SIZE_MAX) == 5 && copied == 5);
    bad_user = true; assert(int64_t(sys_getcwd(buffer, 5)) == -EFAULT); bad_user = false;
    missing = true; assert(int64_t(sys_getcwd(buffer, 5)) == -ENOENT);
}
'''
        with tempfile.TemporaryDirectory(prefix="xj380-getcwd-") as temporary:
            work = Path(temporary)
            (work / "test.cpp").write_text(adapter + handler + cases)
            subprocess.run(["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O2",
                            str(work / "test.cpp"), "-o", str(work / "test")], check=True)
            subprocess.run([str(work / "test")], check=True)


if __name__ == "__main__":
    unittest.main()
