// SPDX-License-Identifier: Apache-2.0
// Opt-in, x86-64 guest diagnostic for successful VirtIO GPU execbuffer calls.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <virtgpu_drm.h>

#if !defined(__x86_64__) || !defined(__GLIBC__)
#error This interposer uses the Linux x86-64 glibc ioctl argument ABI.
#endif

enum { max_samples = 65536 };
struct Sample
{
    uint64_t start_ns, end_ns, realtime_ns;
    uint32_t bytes, tid;
};
struct Header
{
    char magic[8];
    uint32_t count, dropped, pid, sample_bytes;
};
_Static_assert(sizeof(struct Sample) == 32 && sizeof(struct Header) == 24, "timeline layout");

static struct Sample samples[max_samples];
static _Atomic unsigned char finished[max_samples];
static _Atomic uint32_t used;
static int (*real_ioctl)(int, unsigned long, ...);
static const char *out_path;
static pid_t owner;
static __thread uint32_t tid;

static uint64_t clock_ns(clockid_t clock)
{
    struct timespec value;
    if (clock_gettime(clock, &value)) return 0;
    return (uint64_t)value.tv_sec * 1000000000ULL + (uint64_t)value.tv_nsec;
}

__attribute__((constructor)) static void init(void)
{
    const int saved = errno;
    real_ioctl = dlsym(RTLD_NEXT, "ioctl");
    out_path = getenv("XJ380_VIRGL_SUBMIT_TIMELINE");
    owner = getpid();
    errno = saved;
}

static int write_data(int fd, const void *data, size_t bytes)
{
    const unsigned char *read_at = data;
    while (bytes)
    {
        ssize_t written = write(fd, read_at, bytes);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return -1;
        read_at += written;
        bytes -= (size_t)written;
    }
    return 0;
}

static int all_complete(uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        if (!atomic_load_explicit(&finished[i], memory_order_acquire)) return 0;
    return 1;
}

__attribute__((destructor)) static void save(void)
{
    const int saved = errno;
    uint32_t total = atomic_load_explicit(&used, memory_order_acquire);
    uint32_t count = total > max_samples ? max_samples : total;
    if (out_path && owner == getpid() && count && all_complete(count))
    {
        struct Header header = {"XJ3VSUB1", count, total - count, (uint32_t)owner, sizeof(struct Sample)};
        int fd = open(out_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd >= 0)
        {
            int ok = write_data(fd, &header, sizeof(header)) == 0 &&
                     write_data(fd, samples, count * sizeof(struct Sample)) == 0;
            if (close(fd) || !ok) unlink(out_path);
        }
    }
    errno = saved;
}

int ioctl(int fd, unsigned long request, ...)
{
    va_list args;
    va_start(args, request);
    void *argument = va_arg(args, void *);
    va_end(args);
    if (!real_ioctl) return (int)syscall(SYS_ioctl, fd, request, argument);
    if (!out_path ||
        (request != DRM_IOCTL_VIRTGPU_EXECBUFFER && request != _IOC(_IOC_READ | _IOC_WRITE, 'd', 0x42, 32)))
        return real_ioctl(fd, request, argument);

    int saved = errno;
    if (!tid) tid = (uint32_t)syscall(SYS_gettid);
    const uint64_t realtime = clock_ns(CLOCK_REALTIME);
    const uint64_t start = clock_ns(CLOCK_MONOTONIC);
    errno = saved;
    int result = real_ioctl(fd, request, argument);
    saved = errno;
    const uint64_t end = clock_ns(CLOCK_MONOTONIC);
    if (!result && owner == getpid())
    {
        // The flags and size fields begin both supported execbuffer ABIs.
        // Read the size only after the kernel has accepted the caller's argument.
        uint32_t size;
        memcpy(&size, (const unsigned char *)argument + sizeof(uint32_t), sizeof(size));
        uint32_t index = atomic_fetch_add_explicit(&used, 1, memory_order_relaxed);
        if (index < max_samples)
        {
            samples[index] = (struct Sample){start, end, realtime, size, tid};
            atomic_store_explicit(&finished[index], 1, memory_order_release);
        }
    }
    errno = saved;
    return result;
}
