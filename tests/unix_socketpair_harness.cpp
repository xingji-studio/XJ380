// SPDX-License-Identifier: Apache-2.0
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cstddef>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
#include <sys/socket.h>
#include <poll.h>
#include <fcntl.h>
constexpr int SOCK_TYPE_MASK = 15;

struct spin_t { unsigned value; };
#define SPIN_INIT spin_t{0}
thread_local unsigned held_locks;
void spin_lock(spin_t *lock)
{
    // Pair polling/closing must never nest endpoint spin locks. This turns the
    // observed historical ABBA into a deterministic assertion, not a timing test.
    assert(!held_locks);
    while (__atomic_exchange_n(&lock->value, 1, __ATOMIC_ACQUIRE)) std::this_thread::yield();
    ++held_locks;
}
void spin_unlock(spin_t *lock)
{
    --held_locks;
    __atomic_store_n(&lock->value, 0, __ATOMIC_RELEASE);
}
void scheduler_yield() { assert(!held_locks); std::this_thread::yield(); }
std::atomic<unsigned> live_allocations{0};
int fail_allocation = -1;
void *checked_malloc(size_t size)
{
    assert(!held_locks);
    if (fail_allocation == 0) return nullptr;
    if (fail_allocation > 0) --fail_allocation;
    void *value = malloc(size);
    if (value) ++live_allocations;
    return value;
}
void checked_free(void *value)
{
    assert(!held_locks);
    if (value) --live_allocations;
    free(value);
}
struct lock_node { void *data; lock_node *next; };
struct lock_queue { lock_node *head = nullptr; };
lock_queue *queue_init() { assert(!held_locks); return new lock_queue; }
void queue_enqueue(lock_queue *queue, void *data)
{
    assert(!held_locks);
    queue->head = new lock_node{data, queue->head};
}
void queue_remove_node(lock_queue *queue, lock_node *node)
{
    assert(!held_locks);
    lock_node **entry = &queue->head;
    while (*entry != node) entry = &(*entry)->next;
    *entry = node->next;
    delete node;
}
void *queue_dequeue(lock_queue *queue)
{
    assert(!held_locks);
    if (!queue->head) return nullptr;
    void *data = queue->head->data;
    queue_remove_node(queue, queue->head);
    return data;
}
void queue_destroy(lock_queue *queue) { assert(!queue->head); delete queue; }
struct socket_ipv4_config_t;
struct socket_netinfo_t;
#include "provider.inc"
struct fd_file_handle { void *impl; const socket_provider_t *provider; uint64_t flags; };
#include "unix_api.inc"
struct Process { size_t pid; } process{37};
struct Task { Process *parent_group; } task{&process};
using tcb_t = Task *;
Task *get_current_task() { return &task; }
struct UserInfo { uint32_t uid, gid; } user{1000, 1001};
const UserInfo *task_effective_user() { return &user; }
uint32_t user_uid(const UserInfo *owner) { return owner->uid; }
uint32_t user_gid(const UserInfo *owner) { return owner->gid; }
bool signals_pending_quick(Task *) { return false; }
std::atomic<uint32_t> readiness_generation;
uint32_t poll_readiness_snapshot() { return readiness_generation.load(); }
void poll_notify_readiness() { assert(!held_locks); ++readiness_generation; }
void poll_wait_readiness(uint32_t, uint64_t, bool) { scheduler_yield(); }
unsigned files_retired;
std::map<int, fd_file_handle *> fds;
int fail_install = -1, install_count;
int socketfs_alloc_fd_with_provider(void *impl, uint64_t flags, const socket_provider_t *provider)
{
    assert(!held_locks);
    if (install_count++ == fail_install) { provider->close(impl); return -EMFILE; }
    int fd = fds.empty() ? 0 : fds.rbegin()->first + 1;
    fds[fd] = new fd_file_handle{impl, provider, flags};
    return fd;
}
fd_file_handle *fd_detach_descriptor(void *, size_t fd)
{
    auto entry = fds.find(fd);
    if (entry == fds.end()) return nullptr;
    auto *handle = entry->second;
    fds.erase(entry);
    return handle;
}
int fd_retire_handle(fd_file_handle *handle)
{
    assert(!held_locks);
    int result = 0;
    if (handle->provider) result = handle->provider->close(handle->impl);
    else ++files_retired;
    delete handle;
    return result;
}
void close_fd(int fd) { auto *handle = fd_detach_descriptor(nullptr, fd); assert(handle); fd_retire_handle(handle); }
#define malloc checked_malloc
#define free checked_free
#include "unix_production.inc"
#undef malloc
#undef free
using page_directory_t = void;
void *current_user_pagedir() { return nullptr; }
bool fail_copy;
bool copy_to_user_pagedir(void *, void *to, const void *from, size_t size)
{
    assert(!held_locks);
    if (fail_copy) return false;
    memcpy(to, from, size);
    return true;
}
#define SYSCALL_FAULT_(error) uint64_t(-int64_t(error))
#define sys_(name, ...) uint64_t sys_##name(__VA_ARGS__)
#include "pair_syscall.inc"

int main()
{
    void *impl = nullptr;
    fail_allocation = 0;
    assert(unix_create(AF_UNIX, SOCK_STREAM, 0, &impl) == -ENOMEM && live_allocations == 0);
    fail_allocation = 1;
    assert(unix_create(AF_UNIX, SOCK_STREAM, 0, &impl) == -ENOMEM && live_allocations == 0);
    fail_allocation = -1;
    assert(unix_create(AF_UNIX, SOCK_STREAM, 0, &impl) == 0);
    auto *listener = static_cast<unix_sock *>(impl);
    listener->state = UNIX_LISTENING;
    listener->conn_queue = queue_init();
    assert(unix_set_flags(listener, O_NONBLOCK) == 0);
    void *accepted = nullptr;
    assert(unix_accept(listener, &accepted, nullptr, nullptr) == -EAGAIN && !accepted);
    assert(unix_close(listener) == 0 && live_allocations == 0);
    for (int failure : {0, 1})
    {
        fail_install = failure; install_count = 0;
        int pair[2];
        assert(unix_socketpair(SOCK_STREAM, 0, pair) == -EMFILE);
        assert(fds.empty() && live_allocations == 0);
    }
    fail_install = -1;
    int flagged[2];
    assert(unix_socketpair(SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, flagged) == 0);
    for (int fd : flagged) assert(fds[fd]->flags == uint64_t(O_RDWR | O_NONBLOCK | O_CLOEXEC));
    close_fd(flagged[0]); close_fd(flagged[1]);
    assert(live_allocations == 0);
    int copied[2];
    assert(sys_socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, copied) == 0);
    for (int fd : copied) assert(fds[fd]->flags == uint64_t(O_RDWR | O_NONBLOCK | O_CLOEXEC));
    close_fd(copied[0]); close_fd(copied[1]);
    assert(fds.empty() && live_allocations == 0);
    int pair[2];
    assert(unix_socketpair(SOCK_STREAM, 0, pair) == 0);
    auto *a = static_cast<unix_sock *>(fds[pair[0]]->impl);
    auto *b = static_cast<unix_sock *>(fds[pair[1]]->impl);
    assert(a->refcount == 2 && b->refcount == 2 && live_allocations == 4);
    assert(unix_poll(a, POLLIN | POLLOUT) == POLLOUT);
    assert(unix_poll(b, POLLIN) == 0);
    char empty;
    assert(unix_read(b, &empty, 1, O_NONBLOCK) == -EAGAIN);
    char data[1024], received[1024]; memset(data, 0x5a, sizeof(data));
    assert(unix_sendto(a, data, sizeof(data), O_NONBLOCK, nullptr, 0) == sizeof(data));
    assert(unix_recvfrom(b, received, sizeof(received), O_NONBLOCK, nullptr, nullptr) == sizeof(received));
    assert(unix_write(a, data, sizeof(data), 0) == sizeof(data));
    assert(unix_poll(b, POLLIN) == POLLIN);
    assert(unix_read(b, received, sizeof(received), 0) == sizeof(received) && !memcmp(data, received, sizeof(data)));
    socket_peercred credentials{};
    socklen_t credential_size = sizeof(credentials);
    assert(unix_getsockopt(b, SOL_SOCKET, SO_PEERCRED, &credentials, &credential_size) == 0);
    assert(credential_size == sizeof(credentials) && credentials.pid == 37 &&
           credentials.uid == 1000 && credentials.gid == 1001);

    auto send_descriptor = [&](char byte) {
        auto *control = static_cast<UnixRights *>(checked_malloc(sizeof(UnixRights)));
        assert(control);
        *control = {};
        control->references = control->count = 1;
        control->files[0] = new fd_file_handle{};
        assert(unix_send_rights(a, &byte, 1, O_NONBLOCK, &control) == 1 && !control);
    };
    assert(unix_write(a, "p", 1, 0) == 1);
    send_descriptor('a');
    send_descriptor('b');
    send_descriptor('c');
    assert(unix_write(a, "s", 1, 0) == 1);
    UnixRights *peeked = nullptr, *consumed = nullptr;
    assert(unix_receive_rights(b, received, sizeof(received), 0, true, &peeked) == 2);
    assert(peeked && !memcmp(received, "pa", 2));
    assert(unix_receive_rights(b, received, sizeof(received), 0, false, &consumed) == 2);
    assert(consumed == peeked && !memcmp(received, "pa", 2));
    unix_rights_release(peeked);
    assert(files_retired == 0);
    unix_rights_release(consumed);
    assert(unix_read(b, received, sizeof(received), 0) == 3 && !memcmp(received, "bcs", 3));
    assert(files_retired == 3);
    std::thread first([&] { for (int i = 0; i < 10000; ++i) assert(unix_poll(a, POLLIN | POLLOUT) == POLLOUT); });
    std::thread second([&] { for (int i = 0; i < 10000; ++i) assert(unix_poll(b, POLLIN | POLLOUT) == POLLOUT); });
    first.join(); second.join();
    std::atomic<bool> started{false};
    std::thread poller([&] {
        started = true;
        for (int i = 0; i < 10000; ++i) (void)unix_poll(a, POLLIN | POLLOUT);
    });
    while (!started.load()) std::this_thread::yield();
    send_descriptor('d'); // Closing the receiver discards the queued reference.
    close_fd(pair[1]);
    poller.join();
    assert(files_retired == 4);
    assert(unix_poll(a, POLLIN) == POLLHUP);
    assert(unix_read(a, received, sizeof(received), 0) == 0);
    assert(unix_write(a, data, sizeof(data), 0) == -EPIPE);
    close_fd(pair[0]);
    assert(fds.empty() && live_allocations == 0);
    // Both independent provider closes race, as they do when two processes
    // retire opposite endpoints. Each link and original reference is dropped once.
    for (int iteration = 0; iteration < 200; ++iteration)
    {
        assert(unix_socketpair(SOCK_STREAM, 0, pair) == 0);
        auto *left = fd_detach_descriptor(nullptr, pair[0]);
        auto *right = fd_detach_descriptor(nullptr, pair[1]);
        std::thread close_left([&] { fd_retire_handle(left); });
        std::thread close_right([&] { fd_retire_handle(right); });
        close_left.join(); close_right.join();
        assert(fds.empty() && live_allocations == 0);
    }
    return 0;
}
