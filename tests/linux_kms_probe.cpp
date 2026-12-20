#include <asm/unistd.h>
#include <drm/kms_abi.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>

// A Linux-ABI ELF with no loader, libdrm, GBM or Mesa. Failure codes identify
// the first broken boundary even on a guest without redirected stderr.
namespace
{
namespace drm = xj380_drm;
namespace abi = xj380_drm::abi;

long syscall(long number, long a = 0, long b = 0, long c = 0, long d = 0, long e = 0, long f = 0)
{
    register long r10 asm("r10") = d;
    register long r8 asm("r8") = e;
    register long r9 asm("r9") = f;
    asm volatile("syscall" : "+a"(number) : "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                 : "rcx", "r11", "memory");
    return number;
}

long ioctl(long fd, uint32_t request, void *data = nullptr)
{
    return syscall(__NR_ioctl, fd, request, long(data));
}

long sleep_ms(long milliseconds)
{
    const long duration[] = {milliseconds / 1000, milliseconds % 1000 * 1000000};
    return syscall(__NR_clock_nanosleep, 1, 0, long(duration)); // CLOCK_MONOTONIC
}

long take_master(long fd)
{
    for (int i = 0; i < 100; ++i)
    {
        const long result = ioctl(fd, abi::set_master);
        if (result != -EBUSY || sleep_ms(10) < 0) return result;
    }
    return -EBUSY;
}

struct Frame
{
    void *mapping;
    long bytes;
    uint32_t id;
};

int make_frame(long fd, uint16_t width, uint16_t height, uint32_t color, Frame &frame)
{
    abi::DumbCreate dumb{height, width, 32, 0, 0, 0, 0};
    if (ioctl(fd, abi::create_dumb, &dumb) < 0 || !dumb.handle || dumb.pitch < uint32_t(width) * 4 ||
        dumb.pitch % 4 || dumb.size < uint64_t(dumb.pitch) * height) return 6;
    abi::DumbMap map{dumb.handle, 0, 0};
    if (ioctl(fd, abi::map_dumb, &map) < 0) return 7;
    const long address = syscall(__NR_mmap, 0, dumb.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, map.offset);
    if (address <= 0) return 8;
    auto *pixels = reinterpret_cast<uint32_t *>(address);
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x)
            pixels[uint64_t(y) * (dumb.pitch / 4) + x] = color ^ (((x / 64) ^ (y / 64)) & 1 ? 0x00282828 : 0);
    abi::AddFb fb{0, width, height, dumb.pitch, 32, 24, dumb.handle};
    if (ioctl(fd, abi::add_fb, &fb) < 0 || !fb.id) return 9;
    frame = {pixels, long(dumb.size), fb.id};
    return 0;
}

int probe()
{
    constexpr char card[] = "/dev/dri/card0";
    const long fd = syscall(__NR_openat, AT_FDCWD, long(card), O_RDWR | O_CLOEXEC | O_NONBLOCK);
    const long other = syscall(__NR_openat, AT_FDCWD, long(card), O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0 || other < 0) return 1;
    uint32_t crtc = 0, connector = 0;
    abi::Resources resources{};
    resources.crtc_ids = uint64_t(&crtc);
    resources.connector_ids = uint64_t(&connector);
    resources.crtcs = resources.connectors = 1;
    if (ioctl(fd, abi::resources, &resources) < 0 || !crtc || !connector ||
        resources.crtcs != 1 || resources.connectors != 1) return 2;
    drm::Mode mode{};
    abi::Connector output{};
    output.id = connector;
    output.modes = uint64_t(&mode);
    output.mode_count = 1;
    if (ioctl(fd, abi::get_connector, &output) < 0 || output.connection != 1 ||
        output.mode_count != 1 || !mode.hdisplay || !mode.vdisplay) return 3;
    Frame first{}, second{};
    if (const int error = make_frame(fd, mode.hdisplay, mode.vdisplay, 0x002775c1, first)) return error;
    if (const int error = make_frame(fd, mode.hdisplay, mode.vdisplay, 0x00339060, second)) return error;
    abi::Resources isolated{};
    if (ioctl(other, abi::resources, &isolated) < 0 || isolated.fbs != 0) return 4;
    uint32_t invalid_magic = 0;
    if (ioctl(fd, abi::auth_magic, &invalid_magic) != -EACCES) return 19;
    if (take_master(fd) < 0) return 5;
    const long duplicate = syscall(__NR_dup, fd);
    if (duplicate < 0 || syscall(__NR_close, fd) < 0 || ioctl(other, abi::set_master) != -EBUSY) return 10;
    if (ioctl(duplicate, abi::auth_magic, &invalid_magic) != -EINVAL ||
        ioctl(other, abi::auth_magic, &invalid_magic) != -EACCES) return 19;
    abi::Crtc scanout{};
    scanout.connectors = uint64_t(&connector);
    scanout.connector_count = 1;
    scanout.id = crtc;
    scanout.framebuffer = first.id;
    scanout.mode_valid = 1;
    scanout.mode = mode;
    if (ioctl(other, abi::set_crtc, &scanout) != -EACCES ||
        ioctl(duplicate, abi::set_crtc, &scanout) < 0 || sleep_ms(1500) < 0) return 11;
    pollfd event_fd{int(duplicate), POLLIN, 0};
    if (syscall(__NR_poll, long(&event_fd), 1, 0) != 0) return 12;
    constexpr uint64_t cookie = 0x58534b444953504cULL;
    abi::Flip flip{crtc, second.id, 1, 0, cookie};
    if (ioctl(duplicate, abi::page_flip, &flip) < 0) return 13;
    pollfd events[] = {event_fd, {int(other), POLLIN, 0}};
    if (syscall(__NR_poll, long(events), 2, 500) != 1 || events[0].revents != POLLIN || events[1].revents)
        return 14;
    drm::FlipEvent event{};
    if (syscall(__NR_read, duplicate, long(&event), sizeof(event)) != sizeof(event) ||
        event.type != 2 || event.length != sizeof(event) || event.user_data != cookie ||
        event.crtc != crtc || !event.sequence || syscall(__NR_poll, long(&event_fd), 1, 0) != 0) return 15;
    if (sleep_ms(1500) < 0) return 16;
    // Closing the last descriptor must return scanout even if mappings
    // remain. Unmapping later exercises their independent page references.
    if (syscall(__NR_close, duplicate) < 0 || take_master(other) < 0 ||
        ioctl(other, abi::drop_master) < 0) return 17;
    if (ioctl(other, abi::auth_magic, &invalid_magic) != -EACCES) return 19;
    if (syscall(__NR_close, other) < 0) return 17;
    if (syscall(__NR_munmap, long(first.mapping), first.bytes) < 0 ||
        syscall(__NR_munmap, long(second.mapping), second.bytes) < 0) return 18;
    return 0;
}
}

extern "C" [[noreturn]] void kms_probe_run()
{
    syscall(__NR_exit_group, probe());
    __builtin_trap();
}

extern "C" __attribute__((naked)) void _start()
{
    asm volatile("andq $-16, %rsp\n call kms_probe_run\n ud2");
}
