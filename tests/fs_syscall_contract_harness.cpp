// SPDX-License-Identifier: Apache-2.0
// Run the production handlers; platform seams expose unwanted backend calls.
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <limits.h>

struct X64_REGS {};
#undef __CONCAT
#include "syscall_macros.inc"
#define SYSCALL_FAULT_(error) uint64_t(-int64_t(error))
#define unlikely(value) (value)
enum { file_none = 1, file_dir = 2, file_block = 4, file_stream = 8, file_pipe = 0x100,
       file_socket = 0x200, file_delete = 0x4000 };
enum { VFS_STATUS_SUCCESS = 0 };
struct Node { uint64_t size; unsigned type; };
using vfs_node_t = Node *;
struct fd_file_handle { Node *node; uint64_t flags; uint64_t offset; };
static Node node{16, file_none};
static fd_file_handle handle{&node, O_RDWR, 3};
static int pins, backend_calls, backend_error, rename_calls;
static bool native_ext4;
static bool native_memfile;
static bool memfile_is_node(Node *) { return native_memfile; }

struct FdOperation
{
    bool held = false;
    int acquire(int fd) { if (fd != 7) return -EBADF; held = true; ++pins; return 0; }
    fd_file_handle *get() { assert(held); return &handle; }
    ~FdOperation() { if (held) --pins; }
};
struct FdPositionScope { int acquire(FdOperation &) { assert(pins); return 0; } };
static bool gfx_prime_is_file(Node *) { return false; }
static uint64_t gfx_prime_seek(Node *, int64_t, size_t) { assert(false); return 0; }
static int vfs_resize(Node *target, uint64_t size)
{
    assert(pins); ++backend_calls;
    if (backend_error) return -backend_error;
    target->size = size; return 0;
}
static int vfs_last_error() { return backend_error; }
static bool ext4fs_owns_node(Node *) { return native_ext4; }
static int ext4fs_sync(Node *) { assert(pins); ++backend_calls; return -backend_error; }
static void vfs_update(Node *) { assert(pins); ++backend_calls; }
static uint64_t sys_renameat(int oldfd, char *oldpath, int newfd, char *newpath,
                             uint64_t, uint64_t, X64_REGS *)
{
    assert(oldfd == 4 && newfd == 5 && oldpath[0] == 'a' && newpath[0] == 'b');
    ++rename_calls; return uint64_t(-EXDEV);
}

#include "fs_syscalls.inc"

static unsigned failures;
#define CHECK(condition) do { if (!(condition)) { std::printf("FAIL line=%u: %s\n", __LINE__, #condition); ++failures; } } while (0)
static int64_t seek(int64_t offset, size_t whence)
{
    return int64_t(sys_lseek(7, offset, whence, 0, 0, 0, nullptr));
}
static int64_t truncate(uint64_t size)
{
    return int64_t(sys_ftruncate(7, size, 0, 0, 0, 0, nullptr));
}
static int64_t advice(uint64_t offset, uint64_t length, int hint = 0)
{
    return int64_t(sys_fadvise64(7, offset, length, hint, 0, 0, nullptr));
}
static int64_t range(int64_t offset, int64_t length, uint64_t flags)
{
    return int64_t(sys_sync_file_range(7, offset, length, flags, 0, 0, nullptr));
}

int main()
{
    CHECK(rename_calls == 0);
    CHECK(seek(2, SEEK_HOLE) == 16);
    CHECK(handle.offset == 16);
    CHECK(seek(16, SEEK_DATA) == -ENXIO && handle.offset == 16);
    handle.offset = INT64_MAX;
    CHECK(seek(1, SEEK_CUR) == -EINVAL && handle.offset == INT64_MAX);
    CHECK(seek(-1, SEEK_SET) == -EINVAL);
    handle.flags = O_PATH;
    CHECK(seek(0, SEEK_SET) == -EBADF);
    handle.flags = O_RDWR;
    node.type = file_pipe;
    CHECK(seek(0, SEEK_SET) == -ESPIPE);
    node.type = file_none;
    backend_calls = 0;
    CHECK(truncate(uint64_t(-1)) == -EINVAL && backend_calls == 0);
    handle.flags = O_RDONLY;
    CHECK(truncate(0) == -EINVAL && backend_calls == 0);
    handle.flags = O_PATH;
    CHECK(truncate(0) == -EBADF && backend_calls == 0);
    handle.flags = O_RDWR;
    node.type = file_pipe;
    CHECK(truncate(0) == -EINVAL && backend_calls == 0);
    node.type = file_none;
    handle.offset = 12;
    CHECK(truncate(4) == 0 && node.size == 4 && handle.offset == 12);
    backend_error = ENOSPC;
    CHECK(truncate(20) == -ENOSPC && node.size == 4);
    backend_error = 0;
    native_memfile = true;
    node.type = file_delete;
    CHECK(truncate(8) == 0 && node.size == 8 && handle.offset == 12);
    CHECK(range(0, 8, 0) == 0);
    native_memfile = false;
    node.type = file_none;

    CHECK(advice(uint64_t(-1), 0) == -EINVAL);
    CHECK(advice(0, uint64_t(-1)) == -EINVAL);
    CHECK(advice(0, 0, 6) == -EINVAL);
    CHECK(advice(0, 0) == 0);
    handle.flags = O_PATH;
    CHECK(advice(0, 0) == -EBADF);
    handle.flags = O_RDWR;
    node.type = file_pipe;
    CHECK(advice(0, 0) == -ESPIPE);
    CHECK(range(0, 0, 0) == -ESPIPE);
    CHECK(int64_t(sys_fsync(7, 0, 0, 0, 0, 0, nullptr)) == -EINVAL);
    node.type = file_none;
    backend_calls = 0;
    CHECK(range(-1, 0, 0) == -EINVAL && backend_calls == 0);
    CHECK(range(0, -1, 0) == -EINVAL && backend_calls == 0);
    CHECK(range(INT64_MAX - 1, 2, 0) == -EINVAL && backend_calls == 0);
    CHECK(range(0, 0, 8) == -EINVAL && backend_calls == 0);
    CHECK(range(0, 0, 0) == 0 && backend_calls == 0);
    native_ext4 = true;
    backend_error = EIO;
    CHECK(range(0, 4, 7) == -EIO && backend_calls == 1);
    backend_error = 0;
    CHECK(range(0, 4, 2) == 0 && backend_calls == 2);
    CHECK(int64_t(sys_fsync(99, 0, 0, 0, 0, 0, nullptr)) == -EBADF);
    CHECK(pins == 0);
#ifdef TEST_RENAMEAT2
    char oldpath[] = "a", newpath[] = "b";
    CHECK(int64_t(sys_renameat2(4, oldpath, 5, newpath, 0, 0, nullptr)) == -EXDEV && rename_calls == 1);
    CHECK(int64_t(sys_renameat2(4, oldpath, 5, newpath, 1, 0, nullptr)) == -EOPNOTSUPP && rename_calls == 1);
    CHECK(int64_t(sys_renameat2(4, oldpath, 5, newpath, 8, 0, nullptr)) == -EINVAL && rename_calls == 1);
    CHECK(int64_t(sys_renameat2(4, oldpath, 5, newpath, 3, 0, nullptr)) == -EINVAL && rename_calls == 1);
#endif
    std::printf("FS_CONTRACT checks_failed=%u\n", failures);
    return failures ? 1 : 0;
}
