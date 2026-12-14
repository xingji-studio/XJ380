// SPDX-License-Identifier: Apache-2.0
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <initializer_list>
#include <sys/socket.h>
#include <sys/uio.h>

constexpr unsigned file_socket = 1, file_pipe = 2, file_none = 4;
constexpr int VFS_STATUS_FAILED = -1, SIGPIPE = 13;
constexpr size_t USER_IO_BOUNCE_BYTES = 4, USER_IOV_MAX = 1024;
struct Node { unsigned type = 0; uint64_t size = 64; } node;
struct fd_file_handle { Node *node; uint64_t flags = O_RDWR; size_t offset = 9; } descriptor{&node};
struct Process { void *pagedir = nullptr; bool linux_abi = true; uint64_t pid = 1; } process;
struct Task { Process *parent_group = &process; } task;
using pcb_t = Process *;
using page_directory_t = void;
Task *get_current_task() { return &task; }
void *current_user_pagedir() { return nullptr; }
int pins = 0, writes = 0, copies = 0;
bool is_event = false;
struct FdOperation
{
    bool active = false;
    int acquire(int fd) { if (fd != 7) return -EBADF; ++pins; active = true; return 0; }
    fd_file_handle *get() { return &descriptor; }
    ~FdOperation() { if (active) --pins; }
};
struct FdPositionScope { int acquire(FdOperation &) { assert(pins); return 0; } };
// This fixture covers ordinary files, pipes and stream sockets.
bool is_ext4 = false, fail_large = false;
bool ext4fs_owns_node(Node *) { return is_ext4; }
int vfs_check_caller_view(Node *) { return 0; }
enum class LinuxIdMapFileKind;
bool procfs_is_linux_id_map_node(Node *, LinuxIdMapFileKind &) { return false; }
int write_linux_id_map(const FdOperation &, fd_file_handle *, const uint8_t *, size_t) { std::abort(); }
bool linux_desktop_sandbox_trace(Task *) { return false; }
bool try_write_serial_fmt(const char *, ...) { std::abort(); }
bool socket_unix_seqpacket(fd_file_handle *) { return false; }
int64_t unix_packet_send_buffer_user(fd_file_handle *, const uint8_t *, size_t, int) { std::abort(); }
int64_t unix_message_send_user(fd_file_handle *, const msghdr &, uint64_t) { std::abort(); }
void *allocate_bounce(size_t size)
{
    return fail_large && size > USER_IO_BOUNCE_BYTES ? nullptr : std::malloc(size);
}
bool eventfd_is_node(Node *) { return is_event; }
// Filesystem event descriptors have their own production harness.
bool inotify_is_node(Node *) { return false; }
int64_t eventfd_write_user(fd_file_handle *, const void *, size_t size) { return size < 8 ? -EINVAL : 8; }
bool trace_xbps_task() { return false; }
void mirror_linux_output_to_serial(const char *, const void *, size_t) {}
bool user_range_mapped(void *, const void *p, size_t) { return uintptr_t(p) >= 4096; }
bool copy_from_user_pagedir(void *, void *out, const void *in, size_t count)
{
    ++copies;
    if (uintptr_t(in) < 4096) return false;
    memcpy(out, in, count); return true;
}
ssize_t socket_write(Node *, void *, size_t size) { assert(size && pins); ++writes; return size; }
size_t vfs_write(Node *, void *, size_t, size_t size) { assert(size && pins); ++writes; return size; }
void vfs_update(Node *) {}
int vfs_last_error() { return EIO; }
void signal_send_process(Process *, int) {}
bool checked_mul_size(size_t a, size_t b, size_t *out)
{ if (b && a > SIZE_MAX / b) return false; *out = a * b; return true; }
bool checked_add_size(size_t a, size_t b, size_t *out)
{ if (a > SIZE_MAX - b) return false; *out = a + b; return true; }
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define unlikely(x) (x)
#define SYSCALL_FAULT_(error) uint64_t(-int64_t(error))
#define sys_(name, ...) uint64_t sys_##name(__VA_ARGS__)
#define malloc allocate_bounce
#include "zero_write.inc"
#undef malloc

int main()
{
    for (unsigned type : {0u, file_socket})
    {
        node.type = type;
        int before_writes = writes, before_copies = copies;
        assert(sys_write(7, nullptr, 0) == 0);
        assert(sys_writev(7, nullptr, 0) == 0);
        iovec empty[] = {{nullptr, 0}, {reinterpret_cast<void *>(1), 0}};
        assert(sys_writev(7, empty, 2) == 0);
        assert(writes == before_writes && copies == before_copies + 2 && descriptor.offset == 9);
        assert(sys_write(-1, nullptr, 0) == uint64_t(-EBADF));
        assert(sys_write(8, nullptr, 0) == uint64_t(-EBADF));
        assert(sys_writev(8, nullptr, 0) == uint64_t(-EBADF));
        assert(sys_write(7, nullptr, 1) == uint64_t(-EFAULT));
        assert(sys_writev(7, nullptr, 1) == uint64_t(-EFAULT));
        uint8_t payload[] = {'a', 'b'};
        iovec mixed[] = {{nullptr, 0}, {payload, 2}, {nullptr, 0}};
        assert(sys_writev(7, mixed, 3) == 2);
        descriptor.offset = 9;
        iovec fault[] = {{payload, 2}, {nullptr, 1}};
        assert(sys_writev(7, fault, 2) == 2);
        descriptor.offset = 9;
    }
    // The fixture scales the normal bounce limit down to four bytes.
    uint8_t bulk[3 * USER_IO_BOUNCE_BYTES] = {};
    for (unsigned type : {file_none, file_socket, file_pipe})
    {
        node.type = type;
        for (bool ext4 : {false, true})
        {
            is_ext4 = ext4;
            for (bool pressure : {false, true})
            {
                fail_large = pressure;
                descriptor.offset = 0;
                writes = 0;
                assert(sys_write(7, bulk, sizeof(bulk)) == sizeof(bulk));
                assert(writes == (type == file_none && ext4 && !pressure ? 2 : 3));
                assert(descriptor.offset == (type == file_none ? sizeof(bulk) : 0));
            }
        }
    }
    node.type = file_none;
    is_event = true;
    assert(sys_write(7, nullptr, 0) == uint64_t(-EINVAL));
    assert(!pins);
}
