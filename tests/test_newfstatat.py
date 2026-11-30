"""Exercise the production fstatat handler, including glibc's fstat ABI."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class FstatatTests(unittest.TestCase):
    def test_empty_path_and_errors(self):
        source = (ROOT / "OpenXJ380/kernel/syscall/sys.cpp").read_text()
        start = source.index("sys_(newfstatat,")
        handler = source[start:source.index("sys_(statx,", start)]
        harness = r'''
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
constexpr size_t USER_PATH_MAX = 4096;
static int path_calls, fd_calls, last_error;
static bool fail_copy, denied;
static uint64_t fault(int error) { return uint64_t(-int64_t(error)); }
static int copy_string_from_user(char **out, const char *in, size_t)
{
    if (uintptr_t(in) < 4096 || fail_copy) return -EFAULT;
    *out = strdup(in); return *out ? 0 : -ENOMEM;
}
static char *at_resolve_pathname(int fd, char *name)
{
    ++path_calls;
    if (fd != AT_FDCWD && fd != 8) { last_error = ENOTDIR; return nullptr; }
    return strdup(*name ? name : "/cwd");
}
static int vfs_last_error() { return last_error; }
static uint64_t stat_kernel_path(const char *name, struct stat *out)
{
    if (denied) return fault(EACCES);
    if (!strcmp(name, "missing")) return fault(ENOENT);
    memset(out, 0, sizeof(*out)); out->st_ino = !strcmp(name, "/cwd") ? 22 : 33;
    out->st_mode = S_IFREG; return 0;
}
static uint64_t lstat_kernel_path(const char *name, struct stat *out)
{
    auto result = stat_kernel_path(name, out); out->st_mode = S_IFLNK; return result;
}
static uint64_t copy_stat_to_user(struct stat *out, const struct stat *in)
{
    if (uintptr_t(out) < 4096) return fault(EFAULT);
    *out = *in; return 0;
}
static uint64_t sys_fstat(int fd, struct stat *out, uint64_t, uint64_t, uint64_t, uint64_t, void *)
{
    ++fd_calls;
    if (fd != 7 && fd != 8 && fd != 9) return fault(EBADF);
    if (denied) return fault(EACCES);
    struct stat info{}; info.st_ino = fd; info.st_size = 123;
    info.st_mode = fd == 8 ? S_IFDIR : S_IFREG;
    return copy_stat_to_user(out, &info);
}
#define SYSCALL_FAULT_(error) fault(error)
#define sys_(name, ...) static uint64_t sys_##name(__VA_ARGS__, void *regs = nullptr)
''' + handler + r'''
int main()
{
    struct stat info{};
    char empty[] = "", file[] = "library", missing[] = "missing";
    for (int fd : {7, 8, 9}) // ordinary file, directory, O_PATH/unlinked file
    {
        int calls = path_calls;
        assert(!sys_newfstatat(fd, empty, &info, AT_EMPTY_PATH));
        assert(info.st_ino == unsigned(fd) && info.st_size == 123 && path_calls == calls);
        assert(!sys_newfstatat(fd, nullptr, &info, AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW));
    }
    assert(fd_calls == 6);
    assert(!sys_newfstatat(AT_FDCWD, empty, &info, AT_EMPTY_PATH) && info.st_ino == 22);
    assert(!sys_newfstatat(AT_FDCWD, nullptr, &info, AT_EMPTY_PATH) && info.st_ino == 22);
    assert(!sys_newfstatat(8, file, &info, AT_EMPTY_PATH | 0x800) && info.st_ino == 33);
    assert(!sys_newfstatat(AT_FDCWD, file, &info, AT_SYMLINK_NOFOLLOW) && S_ISLNK(info.st_mode));
    assert(sys_newfstatat(7, empty, &info, 0) == fault(ENOENT));
    assert(sys_newfstatat(-1, empty, &info, AT_EMPTY_PATH) == fault(EBADF));
    assert(sys_newfstatat(7, file, &info, 0) == fault(ENOTDIR));
    assert(sys_newfstatat(AT_FDCWD, missing, &info, 0) == fault(ENOENT));
    assert(sys_newfstatat(7, empty, &info, 0x4000) == fault(EINVAL));
    assert(sys_newfstatat(7, nullptr, &info, 0) == fault(EFAULT));
    assert(sys_newfstatat(7, empty, nullptr, AT_EMPTY_PATH) == fault(EFAULT));
    assert(sys_newfstatat(7, empty, (struct stat *)1, AT_EMPTY_PATH) == fault(EFAULT));
    assert(sys_newfstatat(7, (char *)1, &info, AT_EMPTY_PATH) == fault(EFAULT));
    fail_copy = true;
    assert(sys_newfstatat(7, empty, &info, AT_EMPTY_PATH) == fault(EFAULT));
    fail_copy = false; denied = true;
    assert(sys_newfstatat(7, empty, &info, AT_EMPTY_PATH) == fault(EACCES));
}
'''
        harness = "#include <initializer_list>\n" + harness
        with tempfile.TemporaryDirectory(prefix="xj380-fstatat-") as temporary:
            work = Path(temporary)
            (work / "probe.cpp").write_text(harness)
            subprocess.run(["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                            "-fsanitize=address,undefined", str(work / "probe.cpp"), "-o", str(work / "probe")],
                           check=True)
            subprocess.run([str(work / "probe")], check=True, timeout=15,
                           env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1:abort_on_error=1"})


if __name__ == "__main__":
    unittest.main()
