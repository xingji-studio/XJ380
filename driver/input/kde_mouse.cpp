// SPDX-License-Identifier: Apache-2.0
#include <device.h>
#include <dlinker.h>
#include <drm/kms_device.h>
#include <input/kde_mouse.h>
#include <input/kde_mouse_stream.h>
#include <mm/uaccess.h>
#include <proto.hpp>
#include <rtc.h>
#include <syscall/syscall.h>
#include <task/poll.h>

namespace
{
using namespace xj380_mouse;
constexpr auto path = "/dev/input/event1";
constexpr auto name = "XJ380 relative mouse";
constexpr uint32_t rdev = (13U << 8) | 65U;
constexpr unsigned key_bytes = 96; // KEY_CNT / 8 in the Linux input ABI.
struct DeviceId { uint16_t bus, vendor, product, version; };

spin_t stream_lock = SPIN_INIT;
Stream stream;
vfs_node_t endpoint;
void *endpoint_handle;
int input_fsid;
bool first_open, first_read;
uint8_t last_buttons[2];

void close_file(void *opaque)
{
    if (opaque != endpoint_handle) free(opaque);
}

size_t read_file(void *opaque, void *dst, size_t, size_t bytes)
{
    if (opaque == endpoint_handle || !xj380_kms_authenticated_session()) return size_t(-EACCES);
    if (bytes < sizeof(Event)) return size_t(-EINVAL);
    Event batch[32];
    spin_lock(&stream_lock);
    const unsigned count = stream.read(*static_cast<Stream::Reader *>(opaque), batch,
                                       MIN(bytes / sizeof(Event), sizeof(batch) / sizeof(batch[0])));
    spin_unlock(&stream_lock);
    if (!count) return size_t(-EAGAIN);
    memcpy(dst, batch, count * sizeof(Event));
    if (!__atomic_exchange_n(&first_read, true, __ATOMIC_RELAXED))
        try_write_serial_fmt("KDE mouse: first evdev read events=%u\n", count);
    return count * sizeof(Event);
}

errno_t poll_file(void *opaque, size_t events)
{
    if (opaque == endpoint_handle || !xj380_kms_authenticated_session()) return POLLERR;
    spin_lock(&stream_lock);
    const bool readable = stream.readable(*static_cast<Stream::Reader *>(opaque));
    spin_unlock(&stream_lock);
    return readable ? (events & POLLIN) : 0;
}

errno_t reject_create(void *, const char *, vfs_node_t) { return -EOPNOTSUPP; }

vfs_callback callbacks = {
    .mount    = [](const char *, vfs_node_t) -> errno_t { return -ENODEV; },
    .unmount  = [](void *) {},
    .open     = [](void *, const char *, vfs_node_t) {},
    .close    = close_file,
    .read     = read_file,
    .write    = [](void *, const void *, size_t, size_t) -> size_t { return size_t(-EOPNOTSUPP); },
    .readlink = [](vfs_node_t, void *, size_t, size_t) -> size_t { return size_t(-EINVAL); },
    .mkdir    = reject_create,
    .mkfile   = reject_create,
    .link     = reject_create,
    .symlink  = reject_create,
    .stat     = [](void *, vfs_node_t) -> errno_t { return 0; },
    .ioctl    = [](void *, size_t, void *) -> errno_t { return -ENOTTY; },
    .dup      = [](vfs_node_t) -> vfs_node_t { return nullptr; },
    .poll     = poll_file,
    .map      = [](void *, void *, size_t, size_t, size_t, size_t) -> void * { return nullptr; },
    .resize   = [](void *, uint64_t) {},
    .del      = [](void *opaque, vfs_node_t) -> errno_t { return opaque == endpoint_handle ? -EPERM : 0; },
    .rename   = [](void *, const char *) -> errno_t { return -EOPNOTSUPP; },
};

void set_bit(uint8_t *map, unsigned bit)
{
    map[bit / 8] |= 1U << (bit % 8);
}
} // namespace

int xj380_kde_mouse_register()
{
    if (__atomic_load_n(&endpoint, __ATOMIC_ACQUIRE)) return 0;
    if (auto *dir = vfs_open("/dev/input")) vfs_close(dir);
    else if (vfs_mkdir("/dev/input")) return -EIO;
    if (auto *existing = vfs_open(path))
    {
        vfs_close(existing);
        return -EEXIST;
    }
    int fsid = 0;
    if (const int error = vfs_regist_checked("kdemouse", &callbacks, -1, 0x01021994, &fsid)) return error;
    device_t registration{};
    registration.type = DEVICE_STREAM;
    registration.flag = 1;
    strcpy(registration.drive_name, "event1");
    if (regist_device("input", registration) < 0) return -ENODEV;
    auto *node = vfs_open(path);
    if (!node) return -ENODEV;
    endpoint_handle = node->handle;
    node->fsid = fsid;
    node->type = file_stream;
    // Linux applications use compatibility credentials. Only the current
    // authenticated desktop session may open or read this input device.
    node->mode = 0666;
    node->rdev = rdev;
    __atomic_store_n(&input_fsid, fsid, __ATOMIC_RELEASE);
    __atomic_store_n(&endpoint, node, __ATOMIC_RELEASE);
    write_serial_string("KDE mouse: /dev/input/event1 registered\n");
    return 0;
}
EXPORT_SYMBOL(xj380_kde_mouse_register);

void xj380_kde_mouse_set_active(bool active)
{
    if (!__atomic_load_n(&endpoint, __ATOMIC_ACQUIRE)) return;
    spin_lock(&stream_lock);
    if (active)
        for (uint8_t i = 0; i < 2; ++i)
            stream.report(0, 0, __atomic_load_n(&last_buttons[i], __ATOMIC_RELAXED), 0, i, 0, 0);
    stream.set_active(active);
    spin_unlock(&stream_lock);
}
EXPORT_SYMBOL(xj380_kde_mouse_set_active);

void xj380_kde_mouse_report(int dx, int dy, uint8_t buttons, int wheel, uint8_t source)
{
    if (source >= 2) return;
    __atomic_store_n(&last_buttons[source], buttons, __ATOMIC_RELAXED);
    if (!__atomic_load_n(&endpoint, __ATOMIC_ACQUIRE)) return;
    const uint64_t monotonic = bootNanoTime(), realtime = realtime_ns();
    spin_lock(&stream_lock);
    const bool published = stream.report(dx, dy, buttons, wheel, source, monotonic, realtime);
    spin_unlock(&stream_lock);
    if (published) poll_notify_readiness();
}
EXPORT_SYMBOL(xj380_kde_mouse_report);

bool xj380_kde_mouse_is_endpoint(vfs_node_t node)
{
    return node && node == __atomic_load_n(&endpoint, __ATOMIC_ACQUIRE);
}

bool xj380_kde_mouse_is_file(vfs_node_t node)
{
    const auto fsid = __atomic_load_n(&input_fsid, __ATOMIC_ACQUIRE);
    return fsid && node && node->fsid == fsid && !xj380_kde_mouse_is_endpoint(node);
}

int xj380_kde_mouse_open(vfs_node_t node, uint64_t flags, vfs_node_t *opened)
{
    if (!opened || !xj380_kde_mouse_is_endpoint(node)) return -ENODEV;
    *opened = nullptr;
    const auto access = flags & O_ACCMODE;
    if ((access != O_RDONLY && access != O_RDWR) || (flags & (O_PATH | O_TRUNC)) ||
        !xj380_kms_authenticated_session()) return -EACCES;
    auto *reader = static_cast<Stream::Reader *>(malloc(sizeof(Stream::Reader)));
    auto *file = reader ? vfs_node_alloc(nullptr, "event1") : nullptr;
    if (!file)
    {
        free(reader);
        return -ENOMEM;
    }
    spin_lock(&stream_lock);
    *reader = stream.open();
    spin_unlock(&stream_lock);
    file->handle = reader;
    file->type = file_stream | file_delete;
    file->fsid = node->fsid;
    file->mode = node->mode;
    file->owner = node->owner;
    file->group = node->group;
    file->rdev = rdev;
    file->size = uint64_t(-1);
    *opened = file;
    if (!__atomic_exchange_n(&first_open, true, __ATOMIC_RELAXED))
        try_write_serial_fmt("KDE mouse: event1 opened pid=%llu\n",
                             (unsigned long long)get_current_task()->parent_group->pid);
    return 0;
}

int xj380_kde_mouse_ioctl(vfs_node_t node, uint32_t request, void *user)
{
    if (!xj380_kde_mouse_is_file(node)) return -ENOTTY;
    if (!xj380_kms_authenticated_session()) return -EACCES;
    if (((request >> 8) & 0xff) != 'E') return -ENOTTY;
    const unsigned nr = request & 0xff, bytes = (request >> 16) & 0x3fff, direction = request >> 30;
    auto *pagedir = get_current_task()->parent_group->pagedir;
    if (nr == 0xa0 && direction == 1 && bytes == sizeof(int32_t)) // EVIOCSCLOCKID
    {
        int32_t clock;
        if (!copy_from_user_pagedir(pagedir, &clock, user, sizeof(clock))) return -EFAULT;
        if (clock != 0 && clock != 1) return -EINVAL;
        spin_lock(&stream_lock);
        static_cast<Stream::Reader *>(node->handle)->monotonic = clock != 0;
        spin_unlock(&stream_lock);
        return 0;
    }
    if (direction != 2) return -ENOTTY;
    const auto write = [&](const void *src, size_t count, bool fixed = false) -> int {
        if (fixed && count != bytes) return -EINVAL;
        count = MIN(count, bytes);
        return copy_to_user_pagedir(pagedir, user, src, count) ? (fixed ? 0 : int(count)) : -EFAULT;
    };
    const int32_t version = 0x010001;
    const DeviceId identity{0x06, 1, 2, 1}; // BUS_VIRTUAL
    constexpr char phys[] = "xj380/input1", uniq[] = "";
    constexpr uint8_t properties[4] = {1}; // INPUT_PROP_POINTER
    constexpr uint8_t event_types[4] = {7}; // SYN, KEY, REL
    constexpr uint8_t relative[2] = {3, 1}; // X, Y, WHEEL
    uint8_t bitmap[key_bytes]{};
    switch (nr)
    {
    case 0x01: return write(&version, sizeof(version), true);
    case 0x02: return write(&identity, sizeof(identity), true);
    case 0x06: return write(name, strlen(name) + 1);
    case 0x07: return write(phys, sizeof(phys));
    case 0x08: return write(uniq, sizeof(uniq));
    case 0x09: return write(properties, sizeof(properties));
    case 0x18: {
        spin_lock(&stream_lock);
        const uint8_t levels = stream.buttons();
        spin_unlock(&stream_lock);
        for (unsigned bit = 0; bit < 3; ++bit)
            if (levels & (1U << bit)) set_bit(bitmap, btn_left + bit);
        return write(bitmap, sizeof(bitmap));
    }
    case 0x20: return write(event_types, sizeof(event_types));
    case 0x21:
        for (unsigned bit = 0; bit < 3; ++bit) set_bit(bitmap, btn_left + bit);
        return write(bitmap, sizeof(bitmap));
    case 0x22: return write(relative, sizeof(relative));
    default:
        if (nr == 0x19 || nr == 0x1a || nr == 0x1b || (nr >= 0x23 && nr < 0x40))
            return write(bitmap, sizeof(bitmap));
        return -ENOTTY;
    }
}
