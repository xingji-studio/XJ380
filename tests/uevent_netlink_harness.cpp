// SPDX-License-Identifier: Apache-2.0
#include <atomic>
#include <cassert>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <initializer_list>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <mutex>
#include <poll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>

#include "provider.inc"
static_assert(offsetof(socket_netinfo_t, ipv6_gateway) == 88);
using socket_setsockopt_fn = int (*)(void *, int, int, const void *, socklen_t);
struct spin_t
{ int unused; };
#define SPIN_INIT spin_t{0}
#define MIN(a, b) ((a) < (b) ? (a) : (b))
static std::mutex       endpoint_lock;
static thread_local int lock_depth;
static std::atomic<int> allocations{0};
static bool             fail_allocation;
void                    spin_lock(spin_t *)
{
    assert(!lock_depth);
    endpoint_lock.lock();
    ++lock_depth;
}
void spin_unlock(spin_t *)
{
    assert(lock_depth == 1);
    --lock_depth;
    endpoint_lock.unlock();
}
void scheduler_yield()
{
    assert(!lock_depth);
    std::this_thread::yield();
}
void *checked_calloc(size_t count, size_t size)
{
    assert(!lock_depth);
    if (fail_allocation) return nullptr;
    void *result = calloc(count, size);
    if (result) ++allocations;
    return result;
}
void checked_free(void *value)
{
    assert(!lock_depth);
    if (value) --allocations;
    free(value);
}
int socket_get_netinfo(socket_netinfo_t *result)
{
    *result = {};
    return 0;
}
void poll_notify_readiness()
{ assert(!lock_depth); }
static void                    *endpoint;
static const socket_provider_t *provider;
constexpr int                   fixture_fd = 0x6a31;
static bool                     fail_install;
static bool                     udev_daemon_present;
int socketfs_alloc_fd_with_provider(void *value, uint64_t, const socket_provider_t *operations)
{
    if (fail_install)
    {
        operations->close(value);
        return -EMFILE;
    }
    assert(!endpoint);
    endpoint = value;
    provider = operations;
    return fixture_fd;
}
#define calloc checked_calloc
#define free   checked_free
namespace route_backend {
extern const socket_provider_t route_netlink_provider;
#include "route.inc"
} // namespace route_backend
namespace event_backend {
extern const socket_provider_t uevent_netlink_provider;
#include "uevent.inc"
} // namespace event_backend
#undef free
#undef calloc
using route_backend::route_netlink_open;
using route_backend::route_netlink_provider;
using namespace event_backend;
using page_directory_t    = int;
constexpr int socketfs_id = 31;
struct Node
{
    int      fsid;
    uint64_t flags;
};
struct fd_file_handle
{ Node *node; };
struct socketfs_handle_t
{
    socket_provider_t provider;
    void             *socket;
};
static Node        socket_node{socketfs_id, O_RDWR | O_NONBLOCK};
socketfs_handle_t *socketfs_get_handle(Node *)
{
    static socketfs_handle_t handle;
    handle = {*provider, endpoint};
    return &handle;
}
void socketfs_sync_flags(socketfs_handle_t *handle, uint64_t flags)
{
    assert(!lock_depth);
    assert(!handle->provider.set_flags(handle->socket, flags));
}
#include "socket_receive.inc"
struct unix_sock
{ int type; };
static int              pins;
static page_directory_t page_directory;
static bool             fail_copy;
struct FdOperation
{
    bool active = false;
    int  acquire(int fd)
    {
        if (fd != fixture_fd || !endpoint) return -EBADF;
        active = true;
        ++pins;
        return 0;
    }
    fd_file_handle *get()
    {
        static fd_file_handle file{&socket_node};
        assert(active);
        return &file;
    }
    ~FdOperation()
    {
        if (active) --pins;
    }
};
page_directory_t *current_user_pagedir()
{ return &page_directory; }
struct Process
{ page_directory_t *pagedir; } process{&page_directory};
struct Task
{ Process *parent_group; } task{&process};
Task *get_current_task()
{ return &task; }
bool copy_from_user_pagedir(page_directory_t *, void *out, const void *in, size_t size)
{
    assert(!lock_depth);
    if (fail_copy || (size && uintptr_t(in) < 4096)) return false;
    memcpy(out, in, size);
    return true;
}
bool copy_to_user_pagedir(page_directory_t *directory, void *out, const void *in, size_t size)
{
    if (size && uintptr_t(out) < 4096) return false;
    return copy_from_user_pagedir(directory, out, in, size);
}
unix_sock *socket_unix_endpoint(fd_file_handle *)
{ return nullptr; }
int64_t unix_message_receive_user(unix_sock *, fd_file_handle *, msghdr &, msghdr *, uint64_t)
{ return -EOPNOTSUPP; }
bool socket_is_netlink_fd(int fd)
{
    assert(pins);
    return fd == fixture_fd;
}
int socket_getsockopt(int fd, int level, int option, void *value, socklen_t *size)
{
    assert(fd == fixture_fd && pins);
    return provider->getsockopt(endpoint, level, option, value, size);
}
ssize_t socket_recvfrom(int fd, void *buffer, size_t size, uint64_t flags, sockaddr *source, socklen_t *length)
{
    assert(fd == fixture_fd && pins);
    return provider->recvfrom(endpoint, buffer, size, flags | O_NONBLOCK, source, length);
}
constexpr size_t USER_IOV_MAX = 1024, USER_IO_BOUNCE_BYTES = 65536;
#define SYSCALL_FAULT_(error) uint64_t(-int64_t(error))
#define sys_(name, ...)       uint64_t sys_##name(__VA_ARGS__)
#include "netlink_message.inc"
#include "recvmsg.inc"

int dispatch(int domain, int type, int protocol)
{
#include "dispatch.inc"
    return -EAFNOSUPPORT;
}

static int libc_result(int result)
{
    if (result < 0)
    {
        errno = -result;
        return -1;
    }
    return result;
}
extern "C" int socket(int domain, int type, int protocol) noexcept
{
    if (domain != AF_NETLINK || protocol != NETLINK_KOBJECT_UEVENT)
        return int(syscall(SYS_socket, domain, type, protocol));
    int result = dispatch(domain, type & 0xf, protocol);
    if (result >= 0) provider->set_flags(endpoint, type & SOCK_NONBLOCK ? O_NONBLOCK : 0);
    return libc_result(result);
}
extern "C" int close(int fd)
{
    if (fd != fixture_fd) return int(syscall(SYS_close, fd));
    int result = provider->close(endpoint);
    endpoint   = nullptr;
    return libc_result(result);
}
extern "C" int bind(int fd, const sockaddr *address, socklen_t size) noexcept
{
    return fd == fixture_fd ? libc_result(provider->bind(endpoint, address, size))
                            : int(syscall(SYS_bind, fd, address, size));
}
extern "C" int getsockname(int fd, sockaddr *address, socklen_t *size) noexcept
{
    return fd == fixture_fd ? libc_result(provider->getsockname(endpoint, address, size))
                            : int(syscall(SYS_getsockname, fd, address, size));
}
extern "C" int setsockopt(int fd, int level, int option, const void *value, socklen_t size) noexcept
{
    if (fd != fixture_fd) return int(syscall(SYS_setsockopt, fd, level, option, value, size));
    return libc_result(uevent_netlink_setsockopt(endpoint, level, option, value, size));
}

extern "C" ssize_t recvmsg(int fd, msghdr *message, int flags)
{
    if (fd != fixture_fd) return ssize_t(syscall(SYS_recvmsg, fd, message, flags));
    int64_t result = int64_t(sys_recvmsg(fd, message, flags));
    if (result < 0)
    {
        errno = int(-result);
        return -1;
    }
    return ssize_t(result);
}

extern "C" int access(const char *path, int mode) noexcept
{
    if (!strcmp(path, "/run/udev/control"))
    {
        if (udev_daemon_present) return 0;
        errno = ENOENT;
        return -1;
    }
    return int(syscall(SYS_access, path, mode));
}

static void receive_boundaries(uint32_t group)
{
    const char first[] = "first", second[] = "second";
    assert(uevent_netlink_broadcast(first, sizeof(first), group) == 1);
    assert(uevent_netlink_broadcast(second, sizeof(second), group) == 1);
    char  a[sizeof(first)] = {}, b[sizeof(second)] = {};
    iovec vectors[] = {
        {nullptr, 0        },
        {a,       sizeof(a)},
        {b,       sizeof(b)}
    };
    alignas(cmsghdr) unsigned char control[40];
    sockaddr_nl                    sender{};
    msghdr                         message{&sender, sizeof(sender), vectors, 3, control, sizeof(control), -1};
    assert(recvmsg(fixture_fd, &message, 0) == ssize_t(sizeof(first)));
    assert(!memcmp(a, first, sizeof(first)) && !b[0]);
    assert(provider->poll(endpoint, POLLIN) == POLLIN);
    assert(sender.nl_pid == 0 && sender.nl_groups == group && message.msg_namelen == sizeof(sender));
    assert(message.msg_flags == 0 && message.msg_controllen == CMSG_SPACE(sizeof(ucred)));
    cmsghdr *header = CMSG_FIRSTHDR(&message);
    assert(header && header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_CREDENTIALS);
    assert(header->cmsg_len == CMSG_LEN(sizeof(ucred)));
    ucred credentials;
    memcpy(&credentials, CMSG_DATA(header), sizeof(credentials));
    assert(!credentials.pid && !credentials.uid && !credentials.gid);

    // Scatter one datagram over multiple vectors, retaining its exact boundary.
    char  combined[sizeof(second)] = {};
    iovec scatter[]                = {
        {combined,     2                   },
        {combined + 2, sizeof(combined) - 2}
    };
    message = {nullptr, 0, scatter, 2, control, sizeof(control), -1};
    assert(recvmsg(fixture_fd, &message, MSG_PEEK) == ssize_t(sizeof(second)));
    assert(!memcmp(combined, second, sizeof(second)) && !message.msg_flags);
    assert(provider->poll(endpoint, POLLIN) == POLLIN);
    message = {nullptr, 0, scatter, 2, control, sizeof(control), -1};
    assert(recvmsg(fixture_fd, &message, 0) == ssize_t(sizeof(second)));
    assert(!provider->poll(endpoint, POLLIN));

    for (int flags : {0, int(MSG_TRUNC)})
    {
        assert(uevent_netlink_broadcast(second, sizeof(second), group) == 1);
        memset(combined, 0x55, sizeof(combined));
        iovec short_vector{combined, 3};
        message = {nullptr, 0, &short_vector, 1, control, sizeof(control), -1};
        assert(recvmsg(fixture_fd, &message, flags) == (flags ? ssize_t(sizeof(second)) : 3));
        assert(message.msg_flags == MSG_TRUNC && !memcmp(combined, second, 3) && combined[3] == 0x55);
        assert(!provider->poll(endpoint, POLLIN));
    }
    for (size_t capacity : {size_t(0), size_t(8), size_t(16), size_t(20), size_t(27), size_t(28), size_t(32)})
    {
        assert(uevent_netlink_broadcast(first, sizeof(first), group) == 1);
        memset(control, 0xa5, sizeof(control));
        message = {nullptr, 0, vectors, 3, control, capacity, -1};
        assert(recvmsg(fixture_fd, &message, 0) == ssize_t(sizeof(first)));
        assert(message.msg_flags == (capacity < CMSG_LEN(sizeof(ucred)) ? MSG_CTRUNC : 0));
        assert(message.msg_controllen == (capacity < sizeof(cmsghdr) ? 0 : capacity));
        assert(control[capacity] == 0xa5);
        if (capacity >= sizeof(cmsghdr))
            assert(CMSG_FIRSTHDR(&message)->cmsg_len == MIN(capacity, CMSG_LEN(sizeof(ucred))));
    }
    assert(uevent_netlink_broadcast(first, sizeof(first), group) == 1);
    message = {nullptr, 0, nullptr, 0, control, sizeof(control), -1};
    assert(recvmsg(fixture_fd, &message, MSG_TRUNC) == ssize_t(sizeof(first)));
    assert(message.msg_flags == MSG_TRUNC && !provider->poll(endpoint, POLLIN));
    message = {nullptr, 0, vectors, 3, control, sizeof(control), -1};
    assert(recvmsg(fixture_fd, &message, MSG_DONTWAIT) == -1 && errno == EAGAIN);

    assert(uevent_netlink_broadcast(first, sizeof(first), group) == 1);
    message.msg_iovlen = 1025;
    assert(recvmsg(fixture_fd, &message, 0) == -1 && errno == EINVAL);
    message.msg_iovlen = 3;
    fail_copy          = true;
    assert(recvmsg(fixture_fd, &message, 0) == -1 && errno == EFAULT);
    fail_copy = false;
    assert(provider->poll(endpoint, POLLIN) == POLLIN);
    assert(recvmsg(fixture_fd, &message, 0) == ssize_t(sizeof(first)));
    int disabled = 0;
    assert(!setsockopt(fixture_fd, SOL_SOCKET, SO_PASSCRED, &disabled, sizeof(disabled)));
    assert(uevent_netlink_broadcast(first, sizeof(first), group) == 1);
    message = {nullptr, 0, vectors, 3, nullptr, 0, -1};
    assert(recvmsg(fixture_fd, &message, 0) == ssize_t(sizeof(first)));
    assert(!message.msg_flags && !message.msg_controllen && !pins);
}

static void route_receive_boundaries()
{
    assert(dispatch(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE) == fixture_fd);
    struct
    {
        nlmsghdr  header;
        ifinfomsg link;
    } request{};
    request.header = {sizeof(request), RTM_GETLINK, NLM_F_REQUEST | NLM_F_DUMP, 77, 0};
    for (int count = 0; count < 2; ++count)
        assert(provider->sendto(endpoint, &request, sizeof(request), 0, nullptr, 0) == ssize_t(sizeof(request)));

    alignas(nlmsghdr) char bytes[4096]{};
    iovec                  short_vector{bytes, 8};
    alignas(cmsghdr) char  control[32];
    msghdr                 message{nullptr, 0, &short_vector, 1, control, sizeof(control), -1};
    ssize_t                length = recvmsg(fixture_fd, &message, MSG_PEEK | MSG_TRUNC);
    assert(length > 8 && message.msg_flags == MSG_TRUNC && !message.msg_controllen);
    assert(provider->poll(endpoint, POLLIN) == POLLIN);

    iovec vectors[] = {
        {bytes,     8                },
        {bytes + 8, sizeof(bytes) - 8}
    };
    for (int count = 0; count < 2; ++count)
    {
        sockaddr_nl sender{};
        message = {&sender, sizeof(sender), vectors, 2, control, sizeof(control), -1};
        assert(recvmsg(fixture_fd, &message, 0) == length);
        const auto *header = reinterpret_cast<const nlmsghdr *>(bytes);
        assert(header->nlmsg_type == RTM_NEWLINK && header->nlmsg_seq == 77);
        assert(!message.msg_flags && !message.msg_controllen);
        assert(sender.nl_family == AF_NETLINK && !sender.nl_pid && !sender.nl_groups);
        assert(provider->poll(endpoint, POLLIN) == (count ? 0 : POLLIN));
    }
    assert(recvmsg(fixture_fd, &message, MSG_DONTWAIT) == -1 && errno == EAGAIN);
    assert(!close(fixture_fd) && !allocations && !pins);
}

static void endpoint_contracts()
{
    const auto &api   = uevent_netlink_provider;
    void       *first = nullptr, *second = nullptr;
    assert(!api.create(AF_NETLINK, SOCK_RAW, NETLINK_KOBJECT_UEVENT, &first));
    assert(!api.create(AF_NETLINK, SOCK_DGRAM, NETLINK_KOBJECT_UEVENT, &second));
    sockaddr_nl address{AF_NETLINK, 0, 1234, 1};
    assert(!api.bind(first, reinterpret_cast<sockaddr *>(&address), sizeof(address)));
    sockaddr_nl local{};
    socklen_t   length = sizeof(local);
    assert(!api.getsockname(first, reinterpret_cast<sockaddr *>(&local), &length));
    assert(local.nl_pid == 1234 && local.nl_groups == 1);
    assert(api.bind(second, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == -EADDRINUSE);
    assert(!api.close(first));
    assert(!api.bind(second, reinterpret_cast<sockaddr *>(&address), sizeof(address)));
    assert(!api.close(second));
    fail_allocation = true;
    assert(api.create(AF_NETLINK, SOCK_RAW, NETLINK_KOBJECT_UEVENT, &first) == -ENOMEM);
    fail_allocation = false;
    void *sockets[64];
    for (void *&value : sockets)
        assert(!api.create(AF_NETLINK, SOCK_RAW, NETLINK_KOBJECT_UEVENT, &value));
    assert(api.create(AF_NETLINK, SOCK_RAW, NETLINK_KOBJECT_UEVENT, &first) == -ENFILE && !first);
    for (void *value : sockets)
        assert(!api.close(value));
    fail_install = true;
    assert(uevent_netlink_open(SOCK_RAW, NETLINK_KOBJECT_UEVENT) == -EMFILE);
    fail_install = false;
    assert(!allocations);
}

template <typename T>
T symbol(void *library, const char *name)
{
    auto value = reinterpret_cast<T>(dlsym(library, name));
    assert(value);
    return value;
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!library)
    {
        fprintf(stderr, "%s\n", dlerror());
        return 2;
    }
    auto udev_new       = symbol<void *(*)()>(library, "udev_new");
    auto udev_unref     = symbol<void *(*)(void *)>(library, "udev_unref");
    auto monitor_new    = symbol<void *(*)(void *, const char *)>(library, "udev_monitor_new_from_netlink");
    auto monitor_unref  = symbol<void *(*)(void *)>(library, "udev_monitor_unref");
    auto monitor_fd     = symbol<int (*)(void *)>(library, "udev_monitor_get_fd");
    auto monitor_enable = symbol<int (*)(void *)>(library, "udev_monitor_enable_receiving");
    auto monitor_filter =
        symbol<int (*)(void *, const char *, const char *)>(library, "udev_monitor_filter_add_match_subsystem_devtype");
    auto  monitor_receive  = symbol<void *(*)(void *)>(library, "udev_monitor_receive_device");
    auto  device_unref     = symbol<void *(*)(void *)>(library, "udev_device_unref");
    auto  device_action    = symbol<const char *(*)(void *)>(library, "udev_device_get_action");
    auto  device_subsystem = symbol<const char *(*)(void *)>(library, "udev_device_get_subsystem");
    void *udev             = udev_new();
    assert(udev);
    // Check both channels with a daemon present, then the daemon-absent case.
    udev_daemon_present = true;
    for (const char *channel : {"kernel", "udev"})
    {
        errno         = 0;
        void *monitor = monitor_new(udev, channel);
        if (!monitor) fprintf(stderr, "libudev monitor(%s): %s\n", channel, strerror(errno));
        assert(monitor && "KWin monitor construction must succeed");
        assert(monitor_fd(monitor) == fixture_fd);
        assert(!monitor_filter(monitor, "drm", nullptr));
        assert(!monitor_enable(monitor));
        assert(!provider->poll(endpoint, POLLIN));
        sockaddr_nl address{};
        socklen_t   address_size = sizeof(address);
        assert(!provider->getsockname(endpoint, reinterpret_cast<sockaddr *>(&address), &address_size));
        uint32_t expected_group = !strcmp(channel, "kernel") ? 1 : 2;
        assert(address.nl_groups == expected_group);
        const char event[] = "change@/devices/pci0000:00/0000:00:02.0\0ACTION=change\0SUBSYSTEM=drm\0";
        assert(uevent_netlink_broadcast(event, sizeof(event) - 1, expected_group) == 1);
        assert(provider->poll(endpoint, POLLIN) == POLLIN);
        char        buffer[8192];
        sockaddr_nl sender{};
        socklen_t   sender_size = sizeof(sender);
        ssize_t     received    = provider->recvfrom(endpoint, buffer, sizeof(buffer), O_NONBLOCK,
                                                     reinterpret_cast<sockaddr *>(&sender), &sender_size);
        assert(received == ssize_t(sizeof(event) - 1));
        assert(!memcmp(buffer, event, sizeof(event) - 1));
        assert(sender.nl_family == AF_NETLINK && sender.nl_pid == 0 && sender.nl_groups == expected_group);
        assert(!provider->poll(endpoint, POLLIN));
        assert(provider->read(endpoint, buffer, sizeof(buffer), O_NONBLOCK) == -EAGAIN);
        const char device_event[] = "change@/devices/virtual/drm/card0\0ACTION=change\0"
                                    "DEVPATH=/devices/virtual/drm/card0\0SUBSYSTEM=drm\0SEQNUM=1\0";
        assert(uevent_netlink_broadcast(device_event, sizeof(device_event) - 1, expected_group) == 1);
        void *device = monitor_receive(monitor);
        if (!device) fprintf(stderr, "libudev rejected received event: %s\n", strerror(errno));
        assert(device && "libudev must accept the event through the production recvmsg syscall");
        assert(!strcmp(device_action(device), "change"));
        assert(!strcmp(device_subsystem(device), "drm"));
        device_unref(device);
        receive_boundaries(expected_group);
        monitor_unref(monitor);
        assert(!endpoint && allocations == 0);
    }
    udev_daemon_present = false;
    void *monitor       = monitor_new(udev, "udev");
    assert(monitor && !monitor_enable(monitor));
    sockaddr_nl no_daemon{};
    socklen_t   no_daemon_size = sizeof(no_daemon);
    assert(!getsockname(fixture_fd, reinterpret_cast<sockaddr *>(&no_daemon), &no_daemon_size));
    assert(no_daemon.nl_groups == 0);
    monitor_unref(monitor);
    udev_unref(udev);
    dlclose(library);
    route_receive_boundaries();
    endpoint_contracts();
    assert(!pins);
    puts("staged libudev: kernel/udev monitors created, filtered, enabled and receiving events");
}
