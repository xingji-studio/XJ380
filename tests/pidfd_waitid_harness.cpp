// SPDX-License-Identifier: Apache-2.0
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <sys/resource.h>
#include <thread>
#include <vector>

using errno_t = int;
constexpr int EOK = 0, MUTEX_UNLOCKED = 0;
constexpr unsigned EPOLLIN = 1, EPOLLHUP = 16, file_stream = 8, file_delete = 0x4000;
constexpr int SIGCHLD = 17;
struct spin_t { std::mutex lock; };
#define SPIN_INIT {}
static thread_local unsigned locks;
void spin_lock(spin_t *lock) { lock->lock.lock(); ++locks; }
void spin_unlock(spin_t *lock) { assert(locks); --locks; lock->lock.unlock(); }
struct mutex_t { spin_t spin; int state; void *owner, *waiters; int depth; bool recursive; };
void mutex_lock(mutex_t *lock) { assert(!locks); lock->spin.lock.lock(); }
void mutex_unlock(mutex_t *lock) { lock->spin.lock.unlock(); }
struct vfs_node { uint16_t type, fsid; void *handle; uint64_t size, flags; char *name; };
using vfs_node_t = vfs_node *;
#include "vfs_types.inc"
struct fd_file_handle { vfs_node_t node; uint64_t flags; unsigned refs; };
enum TaskStatus { RUNNING, ZOMBIE, WAIT, DEATH, OUT };
struct lock_node { void *data; lock_node *next; };
struct lock_queue { spin_t lock; lock_node *head = nullptr; };
#define queue_foreach(queue, entry) for (lock_node *entry = (queue)->head; entry; entry = entry->next)
struct Task;
struct UserInfo { uint32_t uid = 1000; };
struct LinuxPidNamespace {};
struct Process
{
    uint64_t pid, process_group_id = 1;
    uint32_t fd_cleanup_state = 2;
    uint64_t cpu_runtime_ns = 0;
    LinuxPidNamespace *scope = nullptr;
    int32_t local_pid = 0;
    TaskStatus status = RUNNING;
    Task *wait_owner = nullptr;
    Process *parent_task = nullptr;
    lock_queue *child_pcb = nullptr;
    void *pagedir = nullptr;
    bool linux_abi = true;
    int exit_code = 0;
    UserInfo permission_user = {};
    char name[8] = "test";
};
using pcb_t = Process *;
struct Task { pcb_t parent_group; };
using tcb_t = Task *;
static thread_local Task *current;
Task *get_current_task() { return current; }
LinuxPidNamespace *linux_process_scope(pcb_t p) { return p ? p->scope : nullptr; }
int32_t linux_process_pid(pcb_t p, const LinuxPidNamespace *scope)
{ return !scope ? int32_t(p->pid) : p->scope == scope ? p->local_pid : 0; }
size_t linux_find_global_process_group(const LinuxPidNamespace *, int32_t id) { return size_t(id); }
uint32_t user_uid(const UserInfo *user) { return user->uid; }
static lock_queue processes;
lock_queue *pcb_group_queue = &processes;
void empty() {}
static vfs_callback *callbacks;
static bool reject_install;
int vfs_regist_checked(const char *, vfs_callback *table, int, uint64_t, int *id)
{ assert(!locks); callbacks = table; *id = 17; return 0; }
vfs_node_t vfs_node_alloc(vfs_node_t, const char *name)
{
    assert(!locks);
    auto *node = static_cast<vfs_node_t>(calloc(1, sizeof(vfs_node)));
    node->name = strdup(name);
    return node;
}
static std::mutex fd_lock;
static std::vector<fd_file_handle *> descriptors;
void release(fd_file_handle *handle)
{
    assert(!locks);
    bool final;
    { std::lock_guard<std::mutex> guard(fd_lock); final = !--handle->refs; }
    if (!final) return;
    callbacks->close(handle->node->handle);
    free(handle->node->name); free(handle->node); free(handle);
}
int fd_retire_handle(fd_file_handle *handle) { release(handle); return 0; }
int fd_install_handle(pcb_t, fd_file_handle *handle, int, bool)
{
    assert(!locks);
    handle->refs = 1;
    if (reject_install) return -EMFILE;
    std::lock_guard<std::mutex> guard(fd_lock);
    for (unsigned fd = 0; fd < descriptors.size(); ++fd)
        if (!descriptors[fd]) { descriptors[fd] = handle; return int(fd); }
    descriptors.push_back(handle);
    return int(descriptors.size() - 1);
}
void close_fd(int fd)
{
    fd_file_handle *handle;
    { std::lock_guard<std::mutex> guard(fd_lock); handle = descriptors[fd]; descriptors[fd] = nullptr; }
    release(handle);
}
class FdOperation
{
    fd_file_handle *handle = nullptr;
public:
    ~FdOperation() { if (handle) release(handle); }
    int acquire(int fd)
    {
        assert(!handle);
        std::lock_guard<std::mutex> guard(fd_lock);
        if (fd < 0 || unsigned(fd) >= descriptors.size() || !descriptors[fd]) return -EBADF;
        handle = descriptors[fd]; ++handle->refs; return 0;
    }
    fd_file_handle *get() { return handle; }
    int status_flags(uint64_t &flags) { flags = handle->flags; return 0; }
};
int vfs_ioctl(vfs_node_t, int, void *) { assert(!locks); return 0; }
#include "pidfd.inc"
static std::atomic<bool> pending{false}, copy_entered{false}, copy_continue{false}, pause_copy{false};
static void *bad_copy;
bool copy_to_user_pagedir(void *, void *to, const void *from, size_t size)
{
    assert(!locks);
    if (pause_copy.exchange(false))
    { copy_entered = true; while (!copy_continue.load()) std::this_thread::yield(); }
    if (to == bad_copy) return false;
    memcpy(to, from, size); return true;
}
static unsigned discarded, completed, sleeps;
static void (*sleep_hook)();
void wait4_discard_exit_message(pcb_t, int) { ++discarded; }
bool trace_xbps_wait_task() { return false; }
void write_serial_fmt(const char *, ...) {}
void process_complete_wait(pcb_t child)
{
    assert(child->status == WAIT && child->wait_owner == current);
    auto *family = child->parent_task->child_pcb;
    spin_lock(&family->lock);
    for (lock_node **link = &family->head; *link; link = &(*link)->next)
        if ((*link)->data == child) { *link = (*link)->next; break; }
    child->status = DEATH; child->wait_owner = nullptr; ++completed;
    spin_unlock(&family->lock);
}
bool signals_pending_quick(tcb_t) { return pending.load(); }
void scheduler_sleep_ns(uint64_t)
{ assert(!locks); ++sleeps; if (sleep_hook) { auto hook = sleep_hook; sleep_hook = nullptr; hook(); } }
#define sys_(name, ...) uint64_t sys_##name(__VA_ARGS__)
#define SYSCALL_FAULT_(error) uint64_t(-int64_t(error))
#include "waitid.inc"

int main()
{
    Process parent{10}, child{11}, unrelated{12};
    Task caller{&parent}, other_caller{&parent}; current = &caller;
    lock_queue children;
    parent.child_pcb = &children; child.parent_task = &parent;
    lock_node child_entry{&child, nullptr}, unrelated_entry{&unrelated, nullptr};
    lock_node global_child{&child, &unrelated_entry}, global_parent{&parent, &global_child};
    children.head = &child_entry; processes.head = &global_parent;

    assert(pidfd_create(0, 0) == -EINVAL && pidfd_create(-1, 0) == -EINVAL);
    assert(pidfd_create(11, 1) == -EINVAL && pidfd_create(999, 0) == -ESRCH);
    reject_install = true; assert(pidfd_create(11, 0) == -EMFILE); reject_install = false;
    int fd = int(sys_pidfd_open(11, O_NONBLOCK));
    auto *handle = descriptors[fd]; uint64_t target = 0;
    assert(pidfd_target(handle->node, target) == 0 && target == 11);
    assert(pidfd_target(nullptr, target) == -EBADF);
    assert(handle->flags & O_CLOEXEC);
    assert(callbacks->poll(handle->node->handle, EPOLLIN) == 0);
    assert(callbacks->read(handle->node->handle, nullptr, 0, 8) == size_t(-EINVAL));

    struct Guard { LinuxWaitSiginfo info; uint64_t canary; } output;
    memset(&output, 0xcc, sizeof(output));
    struct rusage usage; memset(&usage, 0xcc, sizeof(usage));
    assert(sys_waitid(1, 11, &output.info, 5, &usage) == 0 && output.info.pid == 0 && output.info.number == 0);
    assert(output.canary == 0xccccccccccccccccULL);
    for (auto byte : reinterpret_cast<const unsigned char (&)[sizeof(usage)]>(usage)) assert(byte == 0);
    assert(int64_t(sys_waitid(3, fd, &output.info, 4, nullptr)) == -EAGAIN);
    assert(int64_t(sys_waitid(3, 999, nullptr, 5, nullptr)) == -EBADF);
    int nonchild = pidfd_create(12, 0);
    assert(int64_t(sys_waitid(3, nonchild, nullptr, 5, nullptr)) == -ECHILD);
    for (int options : {0, 1, 0x20, 0x01000000})
        assert(int64_t(sys_waitid(0, 0, nullptr, options, nullptr)) == -EINVAL);
    assert(int64_t(sys_waitid(4, 11, nullptr, 4, nullptr)) == -EINVAL);
    assert(int64_t(sys_waitid(1, 0, nullptr, 4, nullptr)) == -EINVAL);
    pending = true; assert(int64_t(sys_waitid(1, 11, nullptr, 4, nullptr)) == -EINTR); pending = false;
    assert(sleeps == 0);

    child.status = ZOMBIE; child.exit_code = 37;
    assert(callbacks->poll(handle->node->handle, EPOLLIN) == EPOLLIN);
    assert(sys_waitid(3, fd, &output.info, 4 | 0x01000000, nullptr) == 0);
    assert(child.status == ZOMBIE && !child.wait_owner && !discarded && !completed);
    assert(output.info.pid == 11 && output.info.number == SIGCHLD && output.info.code == 1);
    assert(output.info.status == 37 && output.info.uid == 1000);
    bad_copy = &output.info;
    assert(int64_t(sys_waitid(1, 11, &output.info, 4, nullptr)) == -EFAULT);
    assert(child.status == ZOMBIE && !child.wait_owner && !completed);
    bad_copy = &usage;
    assert(int64_t(sys_waitid(1, 11, &output.info, 4, &usage)) == -EFAULT);
    assert(child.status == ZOMBIE && !completed); bad_copy = nullptr;

    // A competing waiter cannot steal a claimed PCB; close/reuse cannot
    // retarget the original P_PIDFD wait while its user copy is stalled.
    pause_copy = true;
    std::thread waiter([&] { current = &other_caller;
        assert(sys_waitid(3, fd, &output.info, 4, nullptr) == 0); });
    while (!copy_entered.load()) std::this_thread::yield();
    LinuxWaitSiginfo empty;
    assert(sys_waitid(1, 11, &empty, 5, nullptr) == 0 && empty.pid == 0);
    close_fd(fd); assert(pidfd_create(12, 0) == fd);
    copy_continue = true; waiter.join();
    assert(completed == 1 && discarded == 1 && child.status == DEATH && output.info.pid == 11);
    assert(int64_t(sys_waitid(1, 11, nullptr, 5, nullptr)) == -ECHILD);

    // Observation before and after collection never dereferences a dead PCB.
    child.status = ZOMBIE;
    children.head = &child_entry;
    int retained = pidfd_create(11, 0);
    auto *retained_handle = descriptors[retained];
    global_parent.next = &unrelated_entry;
    assert(callbacks->poll(retained_handle->node->handle, 0) == EPOLLHUP);
    assert(callbacks->poll(retained_handle->node->handle, EPOLLIN) == (EPOLLIN | EPOLLHUP));
    global_parent.next = &global_child;

    child.exit_code = process_signal_exit(15);
    assert(sys_waitid(0, 0, &output.info, 4 | 0x01000000, nullptr) == 0);
    assert(output.info.code == 2 && output.info.status == 15);
    child.status = RUNNING;
    sleep_hook = +[] { static_cast<pcb_t>(processes.head->next->data)->status = ZOMBIE; };
    assert(sys_waitid(1, 11, nullptr, 4 | 0x01000000, nullptr) == 0 && sleeps == 1);
    // Model a group publication; waitid must use group identity, never PID mutation.
    child.process_group_id = 11;
    assert(int64_t(sys_waitid(2, 99, nullptr, 5, nullptr)) == -ECHILD);
    assert(sys_waitid(2, 11, &output.info, 4 | 0x01000000, nullptr) == 0 && output.info.pid == 11);
    child.process_group_id = 1;
    assert(sys_waitid(2, 0, nullptr, 5 | 0x01000000, nullptr) == 0);
    assert(child.pid == 11);
    // Preserve the newer provider's CPU accounting and cleanup-before-wait gate.
    child.cpu_runtime_ns = 2500003000ULL;
    assert(sys_waitid(1, 11, nullptr, 4 | 0x01000000, &usage) == 0);
    assert(usage.ru_utime.tv_sec == 2 && usage.ru_utime.tv_usec == 500003);
    child.fd_cleanup_state = 0;
    assert(sys_waitid(1, 11, &output.info, 5, nullptr) == 0 && output.info.pid == 0);
    child.fd_cleanup_state = 2;
    LinuxPidNamespace scope;
    parent.scope = child.scope = &scope;
    parent.local_pid = 1; child.local_pid = 2;
    assert(pidfd_create(11, 0) == -ESRCH);
    int local = pidfd_create(2, O_NONBLOCK);
    assert(local >= 0 && pidfd_target(descriptors[local]->node, target) == 0 && target == 11);
    assert(sys_waitid(3, local, &output.info, 4 | 0x01000000, nullptr) == 0 && output.info.pid == 2);

    for (unsigned index = 0; index < descriptors.size(); ++index)
        if (descriptors[index]) close_fd(int(index));
}
