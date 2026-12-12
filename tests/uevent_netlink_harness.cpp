// SPDX-License-Identifier: Apache-2.0
#include <atomic>
#include <cassert>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <mutex>
#include <poll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>

#include "provider.inc"
static_assert(offsetof(socket_netinfo_t, ipv6_gateway) == 88);
using socket_setsockopt_fn = int (*)(void *, int, int, const void *, socklen_t);
struct spin_t { int unused; };
#define SPIN_INIT spin_t{0}
#define MIN(a, b) ((a) < (b) ? (a) : (b))
static std::mutex endpoint_lock;
static thread_local int lock_depth;
static std::atomic<int> allocations{0};
static bool fail_allocation;
void spin_lock(spin_t *) { assert(!lock_depth); endpoint_lock.lock(); ++lock_depth; }
void spin_unlock(spin_t *) { assert(lock_depth == 1); --lock_depth; endpoint_lock.unlock(); }
void scheduler_yield() { assert(!lock_depth); std::this_thread::yield(); }
void *checked_calloc(size_t count, size_t size)
{
    assert(!lock_depth);
    if (fail_allocation) return nullptr;
    void *result = calloc(count, size);
    if (result) ++allocations;
    return result;
}
void checked_free(void *value) { assert(!lock_depth); if (value) --allocations; free(value); }
int socket_get_netinfo(socket_netinfo_t *result) { *result = {}; return 0; }
void poll_notify_readiness() { assert(!lock_depth); }
static void *endpoint;
static const socket_provider_t *provider;
constexpr int fixture_fd = 0x6a31;
static bool fail_install;
int socketfs_alloc_fd_with_provider(void *value, uint64_t, const socket_provider_t *operations)
{
    if (fail_install) { operations->close(value); return -EMFILE; }
    assert(!endpoint);
    endpoint = value;
    provider = operations;
    return fixture_fd;
}
#define calloc checked_calloc
#define free checked_free
namespace route_backend {
extern const socket_provider_t route_netlink_provider;
#include "route.inc"
}
namespace event_backend {
extern const socket_provider_t uevent_netlink_provider;
#include "uevent.inc"
}
#undef free
#undef calloc
using route_backend::route_netlink_open;
using namespace event_backend;
int dispatch(int domain, int type, int protocol)
{
#include "dispatch.inc"
    return -EAFNOSUPPORT;
}

static int libc_result(int result) { if (result < 0) { errno = -result; return -1; } return result; }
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
    endpoint = nullptr;
    return libc_result(result);
}
extern "C" int bind(int fd, const sockaddr *address, socklen_t size) noexcept
{
    return fd == fixture_fd ? libc_result(provider->bind(endpoint, address, size)) :
                              int(syscall(SYS_bind, fd, address, size));
}
extern "C" int getsockname(int fd, sockaddr *address, socklen_t *size) noexcept
{
    return fd == fixture_fd ? libc_result(provider->getsockname(endpoint, address, size)) :
                              int(syscall(SYS_getsockname, fd, address, size));
}
extern "C" int setsockopt(int fd, int level, int option, const void *value, socklen_t size) noexcept
{
    if (fd != fixture_fd) return int(syscall(SYS_setsockopt, fd, level, option, value, size));
    return libc_result(uevent_netlink_setsockopt(endpoint, level, option, value, size));
}

extern "C" int access(const char *path, int mode) noexcept
{
    if (path && !strcmp(path, "/run/udev/control")) { errno = ENOENT; return -1; }
    return int(syscall(SYS_access, path, mode));
}

template <typename T> T symbol(void *library, const char *name)
{
    auto value = reinterpret_cast<T>(dlsym(library, name));
    assert(value);
    return value;
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!library) { fprintf(stderr, "%s\n", dlerror()); return 2; }
    auto udev_new = symbol<void *(*)()>(library, "udev_new");
    auto udev_unref = symbol<void *(*)(void *)>(library, "udev_unref");
    auto monitor_new = symbol<void *(*)(void *, const char *)>(library, "udev_monitor_new_from_netlink");
    auto monitor_unref = symbol<void *(*)(void *)>(library, "udev_monitor_unref");
    auto monitor_fd = symbol<int (*)(void *)>(library, "udev_monitor_get_fd");
    auto monitor_enable = symbol<int (*)(void *)>(library, "udev_monitor_enable_receiving");
    auto monitor_filter = symbol<int (*)(void *, const char *, const char *)>(
        library, "udev_monitor_filter_add_match_subsystem_devtype");
    void *udev = udev_new();
    assert(udev);
    // KWin requests "udev"; libudev falls back to kernel events when no daemon
    // control socket exists, as in the diagnostic guest.
    for (const char *channel : {"kernel", "udev"})
    {
        errno = 0;
        void *monitor = monitor_new(udev, channel);
        if (!monitor) fprintf(stderr, "libudev monitor(%s): %s\n", channel, strerror(errno));
        assert(monitor && "KWin monitor construction must succeed");
        assert(monitor_fd(monitor) == fixture_fd);
        assert(!monitor_filter(monitor, "drm", nullptr));
        assert(!monitor_enable(monitor));
        assert(!provider->poll(endpoint, POLLIN));
        sockaddr_nl address{};
        socklen_t address_size = sizeof(address);
        assert(!provider->getsockname(endpoint, reinterpret_cast<sockaddr *>(&address), &address_size));
        uint32_t expected_group = !strcmp(channel, "kernel") ? 1 : 2;
        assert(address.nl_groups == expected_group);
        const char event[] = "change@/devices/pci0000:00/0000:00:02.0\0ACTION=change\0SUBSYSTEM=drm\0";
        assert(uevent_netlink_broadcast(event, sizeof(event) - 1, expected_group) == 1);
        assert(provider->poll(endpoint, POLLIN) == POLLIN);
        char buffer[8192];
        sockaddr_nl sender{};
        socklen_t sender_size = sizeof(sender);
        ssize_t received = provider->recvfrom(endpoint, buffer, sizeof(buffer), O_NONBLOCK,
                                              reinterpret_cast<sockaddr *>(&sender), &sender_size);
        assert(received == ssize_t(sizeof(event) - 1));
        assert(!memcmp(buffer, event, sizeof(event) - 1));
        assert(sender.nl_family == AF_NETLINK && sender.nl_pid == 0 && sender.nl_groups == expected_group);
        assert(!provider->poll(endpoint, POLLIN));
        assert(provider->read(endpoint, buffer, sizeof(buffer), O_NONBLOCK) == -EAGAIN);
        monitor_unref(monitor);
        assert(!endpoint && allocations == 0);
    }
    udev_unref(udev);
    dlclose(library);
    puts("staged libudev: kernel/udev monitors created, filtered and enabled");
}
