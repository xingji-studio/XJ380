# SPDX-License-Identifier: Apache-2.0
"""Exercise actual rename syscalls with observable namespace and FD references."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
from ninja_compile import compile_with_ninja
from test_elf_loader import function

ROOT = Path(__file__).resolve().parents[1]


class SyscallRenameTests(unittest.TestCase):
    def test_native_replace_is_single_operation_and_cross_device_does_not_delete(self):
        source = (ROOT / "OpenXJ380/kernel/syscall/sys.cpp").read_text()
        first = source.index("// Native ext4 owns replacement as one journal transaction.")
        last = source.index("sys_(renameat2,", first)
        with tempfile.TemporaryDirectory(prefix="xj380-syscall-rename-") as directory:
            work = Path(directory)
            (work / "syscall_rename_production.inc").write_text(source[first:last])
            binary = work / "rename"
            compile_with_ninja(work, ["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-I", str(work),
                            str(ROOT / "tests/syscall_rename_harness.cpp"), "-o", str(binary)])
            subprocess.run([str(binary)], check=True, timeout=15,
                           env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0:abort_on_error=1",
                                "UBSAN_OPTIONS": "halt_on_error=1"})

    def test_renameat2_forwards_plain_rename_and_rejects_unimplemented_flags(self):
        source = (ROOT / "OpenXJ380/kernel/syscall/sys.cpp").read_text()
        adapter = r'''
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <initializer_list>
#define SYSCALL_FAULT_(error) uint64_t(-int64_t(error))
#define sys_(name, ...) uint64_t sys_##name(__VA_ARGS__, void *regs)
static unsigned calls;
static char old_path[] = "old", new_path[] = "new";
static int frame;
uint64_t sys_renameat(int old_fd, char *old_name, int new_fd, char *new_name,
                      uint64_t unused1, uint64_t unused2, void *regs)
{
    ++calls;
    assert(old_fd == 10 && new_fd == 11 && old_name == old_path && new_name == new_path);
    assert(!unused1 && !unused2 && regs == &frame);
    return uint64_t(-EXDEV);
}
'''
        cases = r'''
int main()
{
    assert(int64_t(sys_renameat2(10, old_path, 11, new_path, 0, &frame)) == -EXDEV && calls == 1);
    for (uint32_t flags : {1U, 2U, 4U, 5U})
        assert(int64_t(sys_renameat2(10, old_path, 11, new_path, flags, &frame)) == -EOPNOTSUPP);
    for (uint32_t flags : {3U, 6U, 7U, 8U, UINT32_MAX})
        assert(int64_t(sys_renameat2(10, old_path, 11, new_path, flags, &frame)) == -EINVAL);
    assert(calls == 1);
}
'''
        with tempfile.TemporaryDirectory(prefix="xj380-renameat2-") as directory:
            work = Path(directory)
            fixture = work / "test.cpp"
            fixture.write_text(adapter + function(source, "sys_(renameat2,") + cases)
            binary = work / "test"
            compile_with_ninja(work, ["clang++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
                                      str(fixture), "-o", str(binary)])
            subprocess.run([str(binary)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
