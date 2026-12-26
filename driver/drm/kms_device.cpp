#include <device.h>
#include <dlinker.h>
#include <drm/kms_abi.h>
#include <drm/kms_device.h>
#include <mm/page.h>
#include <mm/shared_frame.h>
#include <mm/uaccess.h>
#include <mutex.h>
#include <proto.hpp>
#include <syscall/fd_lifetime.h>
#include <syscall/syscall.h>
#include <task/fs_context.h>
#include <task/poll.h>
#include <task/termination.h>
#include <user/permissions.h>
#include <user/user.h>

// The freestanding tree has no C++ standard library headers.
inline void *operator new(size_t, void *storage) noexcept
{ return storage; }

int xj380_kms_publish_info();

namespace {
using namespace xj380_drm;
namespace uapi                   = xj380_drm::abi;
constexpr unsigned slots         = 32;
constexpr uint32_t primary_plane = 4;
constexpr uint32_t dpms_property  = 5;
constexpr uint64_t map_stride    = 1ULL << 26;
constexpr uint64_t file_budget   = 128ULL << 20;
constexpr uint64_t device_budget = 256ULL << 20;
constexpr uint32_t card_rdev     = 226U << 8;

struct Backing
{
    uint64_t *pages;
    uint64_t  bytes;
    uint32_t  references;
};

struct Buffer
{
    Backing *backing;
    uint32_t handle, references;
};

struct PrimeFile
{
    Backing *backing;
    bool     writeable;
};

struct Fb
{
    Layout   layout;
    Buffer  *buffer;
    uint32_t id;
};

struct File
{
    OpenFile flips;
    Buffer   buffers[slots]{};
    Fb       framebuffers[slots]{};
    uint64_t allocated   = 0;
    uint32_t next_handle = 0, next_fb = 0;
    bool     universal = false;
    bool     ready     = false;
};

Card       card;
mutex_t    card_lock = {SPIN_INIT, MUTEX_UNLOCKED, NULL, NULL, 0, true};
vfs_node_t endpoint;
void      *endpoint_handle;
bool (*authorized)();
bool     primary_master;
unsigned trace_budget;
int      kms_fsid;
int      prime_fsid;
uint64_t allocated;

bool is_prime_file(vfs_node_t node)
{
    const auto fsid = __atomic_load_n(&prime_fsid, __ATOMIC_ACQUIRE);
    return node && fsid && node->fsid == fsid;
}
extern bool irq_gate();

class Guard {
    int status_;

  public:
    Guard() : status_(mutex_lock_recoverable(&card_lock)) {}
    ~Guard()
    {
        if (!status_) mutex_unlock(&card_lock);
    }
    int error() const
    { return status_; }
};

class DeviceOperation {
    KernelOperationScope operation_;
    const bool           was_enabled_ = are_interrupts_enabled();

  public:
    DeviceOperation()
    {
        if (irq_gate()) enable_intr();
    }
    ~DeviceOperation()
    {
        if (!was_enabled_) disable_intr();
    }
};

bool copy_in(void *dst, uint64_t src, size_t bytes)
{
    return copy_from_user_pagedir(get_current_task()->parent_group->pagedir, dst, reinterpret_cast<const void *>(src),
                                  bytes);
}

bool copy_out(uint64_t dst, const void *src, size_t bytes)
{ return copy_to_user_pagedir(get_current_task()->parent_group->pagedir, reinterpret_cast<void *>(dst), src, bytes); }

template <class T>
int write_out(void *target, const T &value)
{ return copy_out(uint64_t(target), &value, sizeof(value)) ? 0 : -EFAULT; }

template <class T>
bool write_one(uint64_t target, uint32_t capacity, const T &value)
{ return !capacity || copy_out(target, &value, sizeof(value)); }

int write_connector_properties(uint64_t ids, uint64_t values, uint32_t capacity)
{
    if (!capacity) return 0;
    uint64_t value;
    {
        Guard lock;
        if (lock.error()) return lock.error();
        value = static_cast<uint64_t>(card.dpms());
    }
    if (!copy_out(ids, &dpms_property, sizeof(dpms_property)) || !copy_out(values, &value, sizeof(value)))
        return -EFAULT;
    return 0;
}

Buffer *find_buffer(File &file, uint32_t handle)
{
    for (auto &buffer : file.buffers)
        if (handle && buffer.handle == handle) return &buffer;
    return nullptr;
}

Fb *find_fb(File &file, uint32_t id)
{
    for (auto &frame : file.framebuffers)
        if (id && frame.id == id) return &frame;
    return nullptr;
}

bool retain_backing(Backing *backing)
{
    if (!backing || backing->references == uint32_t(-1)) return false;
    ++backing->references;
    return true;
}

// Call only while holding card_lock. GEM handles, framebuffer references and
// exported PRIME descriptors all retain the same allocation independently.
void release_backing(Backing *backing)
{
    if (--backing->references) return;
    for (uint64_t i = 0; i < backing->bytes / PAGE_SIZE; ++i)
        shared_frame_release(backing->pages[i]);
    allocated -= backing->bytes;
    free(backing->pages);
    free(backing);
}

void release_buffer(File &file, Buffer &buffer)
{
    if (--buffer.references) return;
    file.allocated -= buffer.backing->bytes;
    release_backing(buffer.backing);
    buffer = {};
}

int create_buffer(File &file, uapi::DumbCreate &args, void *user)
{
    Layout   layout = {};
    uint64_t size   = 0;
    if (args.flags || !dumb_layout(args.width, args.height, args.bpp, layout, size)) return -EINVAL;
    const uint64_t bytes = (size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    if (bytes > file_budget - file.allocated || bytes > device_budget - allocated) return -ENOMEM;
    Buffer *buffer = nullptr;
    for (auto &entry : file.buffers)
        if (!entry.references)
        {
            buffer = &entry;
            break;
        }
    if (!buffer || file.next_handle == uint32_t(-1)) return -ENOSPC;
    auto *backing = static_cast<Backing *>(calloc(1, sizeof(Backing)));
    auto *pages   = static_cast<uint64_t *>(calloc(bytes / PAGE_SIZE, sizeof(uint64_t)));
    if (!backing || !pages)
    {
        free(backing);
        free(pages);
        return -ENOMEM;
    }
    for (uint64_t i = 0; i < bytes / PAGE_SIZE; ++i)
    {
        pages[i] = shared_frame_allocate();
        if (!pages[i])
        {
            while (i)
                shared_frame_release(pages[--i]);
            free(pages);
            free(backing);
            return -ENOMEM;
        }
    }
    const uint32_t handle = file.next_handle + 1;
    args.handle           = handle;
    args.pitch            = layout.pitch;
    args.size             = bytes;
    if (const int error = write_out(user, args))
    {
        for (uint64_t i = 0; i < bytes / PAGE_SIZE; ++i)
            shared_frame_release(pages[i]);
        free(pages);
        free(backing);
        return error;
    }
    *backing          = {pages, bytes, 1};
    *buffer           = {backing, handle, 1};
    file.next_handle  = handle;
    file.allocated   += bytes;
    allocated        += bytes;
    return 0;
}

template <class T>
int add_frame(File &file, uint32_t handle, const Layout &layout, T &args, void *user)
{
    auto *buffer = find_buffer(file, handle);
    if (!buffer || !valid_layout(layout, buffer->backing->bytes)) return -EINVAL;
    for (auto &entry : file.framebuffers)
        if (!entry.id)
        {
            if (file.next_fb == uint32_t(-1)) return -ENOSPC;
            args.id = ++file.next_fb;
            if (const int error = write_out(user, args)) return error;
            ++buffer->references;
            entry = {layout, buffer, args.id};
            return 0;
        }
    return -ENOSPC;
}

Framebuffer scanout_frame(const Fb &fb)
{
    return {fb.buffer->backing->pages, fb.buffer->backing->bytes, fb.layout,
            [](const void *storage, uint64_t offset, uint64_t &span) -> const uint8_t * {
                const auto    *pages    = static_cast<const uint64_t *>(storage);
                const uint64_t relative = offset % PAGE_SIZE;
                span                    = PAGE_SIZE - relative;
                return static_cast<const uint8_t *>(phys_to_virt(pages[offset / PAGE_SIZE])) + relative;
            }};
}

int present(File &file, uint32_t id, bool event, uint64_t cookie)
{
    if (!authorized() || !card.is_master(file.flips)) return -EACCES;
    auto *fb = find_fb(file, id);
    if (!fb) return -ENOENT;
    const bool first  = !card.current_framebuffer();
    const int  result = card.present(file.flips, id, scanout_frame(*fb), event, cookie);
    if (first && !result && primary_master)
        try_write_serial_fmt("display DRM: first scanout pid=%llu fb=%u\n",
                             (unsigned long long)get_current_task()->parent_group->pid, id);
    if (!result && event) __atomic_store_n(&file.ready, true, __ATOMIC_RELEASE);
    return result;
}

int set_connector_property(File &file, uint32_t connector, uint32_t property, uint64_t value)
{
    if (connector != connector_id) return -ENOENT;
    if (property != dpms_property || value > static_cast<uint64_t>(Dpms::Off)) return -EINVAL;
    Guard lock;
    if (lock.error()) return lock.error();
    if (!card.is_master(file.flips)) return -EACCES;
    const auto state = static_cast<Dpms>(value);
    if (state == Dpms::On && card.dpms() != Dpms::On && card.current_framebuffer())
    {
        const auto *fb = find_fb(file, card.current_framebuffer());
        if (!fb) return -ENOENT;
        const auto frame = scanout_frame(*fb);
        return card.set_dpms(file.flips, state, &frame);
    }
    return card.set_dpms(file.flips, state);
}

void close_file(void *opaque)
{
    if (opaque == endpoint_handle) return;
    DeviceOperation operation;
    Guard           lock;
    if (lock.error()) return;
    auto *file = static_cast<File *>(opaque);
    card.close(file->flips);
    for (auto &fb : file->framebuffers)
        if (fb.id) release_buffer(*file, *fb.buffer);
    for (auto &buffer : file->buffers)
        if (buffer.handle) release_buffer(*file, buffer);
    free(file);
}

size_t read_file(void *opaque, void *dst, size_t, size_t bytes)
{
    if (opaque == endpoint_handle) return size_t(-ENODEV);
    if (bytes < sizeof(FlipEvent)) return size_t(-EINVAL);
    DeviceOperation operation;
    Guard           lock;
    if (lock.error()) return size_t(lock.error());
    auto          *file = static_cast<File *>(opaque);
    const uint32_t count =
        file->flips.drain(static_cast<FlipEvent *>(dst), MIN(bytes / sizeof(FlipEvent), OpenFile::capacity));
    __atomic_store_n(&file->ready, file->flips.readable(), __ATOMIC_RELEASE);
    return count ? count * sizeof(FlipEvent) : size_t(-EAGAIN);
}

errno_t poll_file(void *opaque, size_t events)
{
    if (opaque == endpoint_handle) return 0;
    const auto &file = *static_cast<File *>(opaque);
    return events & (POLLOUT | (__atomic_load_n(&file.ready, __ATOMIC_ACQUIRE) ? POLLIN : 0));
}

void *map_file_impl(void *opaque, void *addr, size_t offset, size_t bytes, size_t prot, size_t flags)
{
    const auto error = [](int code) { return reinterpret_cast<void *>(-int64_t(code)); };
    if (opaque == endpoint_handle || !bytes || (offset & (PAGE_SIZE - 1)) || (bytes & (PAGE_SIZE - 1)) ||
        (flags & 3) != MAP_SHARED || !prot || (prot & ~(PROT_READ | PROT_WRITE)) || offset / map_stride > uint32_t(-1))
        return error(EINVAL);
    DeviceOperation operation;
    Guard           lock; // mmap already holds the VM operation mutex.
    if (lock.error()) return error(-lock.error());
    auto    *buffer   = find_buffer(*static_cast<File *>(opaque), offset / map_stride);
    uint64_t relative = offset % map_stride;
    if (!buffer || relative >= buffer->backing->bytes || bytes > buffer->backing->bytes - relative)
        return error(EINVAL);
    const uint64_t permissions =
        PTE_PRESENT | PTE_USER | PTE_NO_EXECUTE | PTE_SHARED_FRAME | (prot & PROT_WRITE ? PTE_WRITEABLE : 0);
    auto  *pagedir = get_current_task()->parent_group->pagedir;
    size_t done    = 0;
    for (; done < bytes; done += PAGE_SIZE)
    {
        uint64_t frame = buffer->backing->pages[(relative + done) / PAGE_SIZE];
        if (!shared_frame_retain(frame)) break;
        if (!page_map_new_user_page(pagedir, uint64_t(addr) + done, frame, permissions))
        {
            shared_frame_release(frame);
            break;
        }
    }
    if (done == bytes) return addr;
    unmap_page_range(pagedir, uint64_t(addr), done);
    return error(ENOMEM);
}

bool trace_command()
{
    if (!primary_master) return false;
    auto remaining = __atomic_load_n(&trace_budget, __ATOMIC_RELAXED);
    while (remaining)
        if (__atomic_compare_exchange_n(&trace_budget, &remaining, remaining - 1, false, __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED))
            return true;
    return false;
}

void *map_file(void *opaque, void *addr, size_t offset, size_t bytes, size_t prot, size_t flags)
{
    void *result = map_file_impl(opaque, addr, offset, bytes, prot, flags);
    if (trace_command())
    {
        const int64_t value = int64_t(result);
        const int     error = value < 0 ? int(value) : 0;
        try_write_serial_fmt("[kms-first-frame] mmap bytes=%llu result=%d\n", (unsigned long long)bytes, error);
    }
    return result;
}

errno_t reject_mount(const char *, vfs_node_t)
{ return -ENODEV; }
void   ignore(void *) {}
void   ignore_open(void *, const char *, vfs_node_t) {}
size_t reject_write(void *, const void *, size_t, size_t)
{ return size_t(-EOPNOTSUPP); }
size_t reject_read(void *, void *, size_t, size_t)
{ return size_t(-EOPNOTSUPP); }
size_t reject_readlink(vfs_node_t, void *, size_t, size_t)
{ return size_t(-EINVAL); }
errno_t reject_create(void *, const char *, vfs_node_t)
{ return -EOPNOTSUPP; }
errno_t card_stat(void *, vfs_node_t node)
{
    node->rdev = card_rdev;
    return 0;
}
errno_t reject_ioctl(void *, size_t, void *)
{ return -ENOTTY; }
vfs_node_t reject_dup(vfs_node_t)
{ return nullptr; }
void    reject_resize(void *, uint64_t) {}
errno_t delete_file(void *opaque, vfs_node_t)
{ return opaque == endpoint_handle ? -EPERM : 0; }
errno_t reject_rename(void *, const char *)
{ return -EOPNOTSUPP; }

void close_prime(void *opaque)
{
    DeviceOperation operation;
    Guard           lock;
    if (lock.error()) return;
    auto *prime = static_cast<PrimeFile *>(opaque);
    release_backing(prime->backing);
    free(prime);
}

void *map_prime(void *opaque, void *addr, size_t offset, size_t bytes, size_t prot, size_t flags)
{
    const auto error = [](int code) { return reinterpret_cast<void *>(-int64_t(code)); };
    auto      *prime = static_cast<PrimeFile *>(opaque);
    if (!prime || !prime->backing || !bytes || (offset & (PAGE_SIZE - 1)) || (bytes & (PAGE_SIZE - 1)) ||
        (flags & 3) != MAP_SHARED || !prot || (prot & ~(PROT_READ | PROT_WRITE)) ||
        ((prot & PROT_WRITE) && !prime->writeable) || offset > prime->backing->bytes ||
        bytes > prime->backing->bytes - offset)
        return error((prot & PROT_WRITE) && prime && !prime->writeable ? EACCES : EINVAL);
    DeviceOperation operation;
    auto           *pagedir = get_current_task()->parent_group->pagedir;
    const uint64_t  permissions =
        PTE_PRESENT | PTE_USER | PTE_NO_EXECUTE | PTE_SHARED_FRAME | (prot & PROT_WRITE ? PTE_WRITEABLE : 0);
    size_t done = 0;
    for (; done < bytes; done += PAGE_SIZE)
    {
        const uint64_t frame = prime->backing->pages[offset / PAGE_SIZE + done / PAGE_SIZE];
        if (!shared_frame_retain(frame)) break;
        if (!page_map_new_user_page(pagedir, uint64_t(addr) + done, frame, permissions))
        {
            shared_frame_release(frame);
            break;
        }
    }
    if (done == bytes) return addr;
    unmap_page_range(pagedir, uint64_t(addr), done);
    return error(ENOMEM);
}

errno_t prime_ioctl(void *, size_t request, void *user)
{
    if (request != uapi::dma_buf_sync) return -ENOTTY;
    uapi::DmaBufSync args{};
    if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
    // These pages are CPU-coherent shared RAM; no device cache maintenance is
    // needed for START/END, but still validate the dma-buf sync contract.
    return (args.flags & ~uint64_t(7)) || !(args.flags & 3) ? -EINVAL : 0;
}

errno_t prime_stat(void *, vfs_node_t)
{ return 0; }
errno_t prime_poll(void *, size_t events)
{ return events & (POLLIN | POLLOUT); }

vfs_callback prime_callbacks = {
    .mount    = reject_mount,
    .unmount  = ignore,
    .open     = ignore_open,
    .close    = close_prime,
    .read     = reject_read,
    .write    = reject_write,
    .readlink = reject_readlink,
    .mkdir    = reject_create,
    .mkfile   = reject_create,
    .link     = reject_create,
    .symlink  = reject_create,
    .stat     = prime_stat,
    .ioctl    = prime_ioctl,
    .dup      = reject_dup,
    .poll     = prime_poll,
    .map      = map_prime,
    .resize   = reject_resize,
    .del      = delete_file,
    .rename   = reject_rename,
};

int release_retained_backing(Backing *backing)
{
    Guard lock;
    if (lock.error()) return lock.error();
    release_backing(backing);
    return 0;
}

int export_prime(File &file, void *user)
{
    uapi::PrimeHandle args{};
    if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
    if (args.flags & ~(uint32_t(O_CLOEXEC) | uint32_t(uapi::prime_export))) return -EINVAL;
    Backing *backing = nullptr;
    {
        Guard lock;
        if (lock.error()) return lock.error();
        auto *buffer = find_buffer(file, args.handle);
        if (!buffer) return -ENOENT;
        backing = buffer->backing;
        if (!retain_backing(backing)) return -EMFILE;
    }

    auto *prime = static_cast<PrimeFile *>(calloc(1, sizeof(PrimeFile)));
    if (!prime)
    {
        release_retained_backing(backing);
        return -ENOMEM;
    }
    prime->backing   = backing;
    prime->writeable = (args.flags & uapi::prime_export) != 0;
    auto *node       = vfs_node_alloc(nullptr, "dmabuf:xj380-kms");
    auto *descriptor = static_cast<fd_file_handle *>(calloc(1, sizeof(fd_file_handle)));
    if (!node || !descriptor)
    {
        if (node)
        {
            node->fsid   = prime_fsid;
            node->type   = file_none | file_delete;
            node->handle = prime;
            vfs_close(node);
        }
        else
        {
            free(descriptor);
            free(prime);
            release_retained_backing(backing);
        }
        return -ENOMEM;
    }
    const uint64_t descriptor_flags = (prime->writeable ? O_RDWR : O_RDONLY) | (args.flags & O_CLOEXEC);
    node->type                      = file_none | file_delete;
    node->fsid                      = prime_fsid;
    node->size                      = backing->bytes;
    node->owner                     = user_uid(task_effective_user());
    node->group                     = user_gid(task_effective_user());
    // Read-only exports still allow DMA_BUF_IOCTL_SYNC. VMA write rights are
    // checked separately against the descriptor's O_RDONLY flags.
    node->mode        = 0600;
    node->flags       = descriptor_flags;
    node->handle      = prime;
    descriptor->node  = node;
    descriptor->flags = descriptor_flags;

    FdOperation publisher;
    const int   fd = publisher.install(get_current_task()->parent_group, descriptor, 0, false);
    if (fd < 0)
    {
        fd_retire_handle(descriptor);
        return fd;
    }
    args.fd = fd;
    if (!copy_out(uint64_t(user), &args, sizeof(args)))
    {
        auto *removed = fd_detach_descriptor_if(get_current_task()->parent_group, fd, publisher.get());
        if (removed) fd_retire_handle(removed);
        return -EFAULT;
    }
    return 0;
}

int import_prime(File &file, void *user)
{
    uapi::PrimeHandle args{};
    if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
    if (args.flags || args.fd < 0) return -EINVAL;
    FdOperation source;
    if (const int error = source.acquire(args.fd)) return error;
    auto *source_node = source.get() ? source.get()->node : nullptr;
    if (!is_prime_file(source_node)) return -EINVAL;
    auto *prime = static_cast<PrimeFile *>(source_node->handle);
    if (!prime || !prime->backing) return -EINVAL;

    MmOperationScope memory;
    Guard            lock;
    if (lock.error()) return lock.error();
    for (auto &buffer : file.buffers)
        if (buffer.handle && buffer.backing == prime->backing)
        {
            args.handle = buffer.handle;
            return write_out(user, args);
        }
    Buffer *slot = nullptr;
    for (auto &buffer : file.buffers)
        if (!buffer.references)
        {
            slot = &buffer;
            break;
        }
    if (!slot || file.next_handle == uint32_t(-1)) return -ENOSPC;
    if (prime->backing->bytes > file_budget - file.allocated) return -ENOMEM;
    if (prime->backing->references == uint32_t(-1)) return -EMFILE;
    const uint32_t handle = file.next_handle + 1;
    args.handle           = handle;
    if (const int error = write_out(user, args)) return error;
    ++prime->backing->references;
    *slot             = {prime->backing, handle, 1};
    file.next_handle  = handle;
    file.allocated   += prime->backing->bytes;
    return 0;
}

vfs_callback callbacks = {
    .mount    = reject_mount,
    .unmount  = ignore,
    .open     = ignore_open,
    .close    = close_file,
    .read     = read_file,
    .write    = reject_write,
    .readlink = reject_readlink,
    .mkdir    = reject_create,
    .mkfile   = reject_create,
    .link     = reject_create,
    .symlink  = reject_create,
    .stat     = card_stat,
    .ioctl    = reject_ioctl,
    .dup      = reject_dup,
    .poll     = poll_file,
    .map      = map_file,
    .resize   = reject_resize,
    .del      = delete_file,
    .rename   = reject_rename,
};
} // namespace

extern bool no_interrupt;
namespace {
bool irq_gate()
{ return !no_interrupt && scheduler_is_enabled(); }
} // namespace

bool xj380_kms_admin_session()
{
    const auto task = get_current_task();
    return task && user_session_is_ready() && current_user && current_user->user_type == XUT_Admin &&
           !task_fs_is_restricted(task) && permissions_current_type() == XUT_Admin;
}
EXPORT_SYMBOL(xj380_kms_admin_session);

bool xj380_kms_authenticated_admin_session()
{
    const auto task = get_current_task();
    UserInfo   session{};
    uint64_t   generation = 0;
    return task && task->parent_group && !task_fs_is_restricted(task) &&
           permissions_session_snapshot(&session, &generation) && generation &&
           task->parent_group->linux_session_principal == generation && session.user_type == XUT_Admin &&
           permissions_current_type() == XUT_Admin;
}
EXPORT_SYMBOL(xj380_kms_authenticated_admin_session);

bool xj380_kms_authenticated_session()
{
    const auto task = get_current_task();
    UserInfo   session{};
    uint64_t   generation = 0;
    return task && task->parent_group && !task_fs_is_restricted(task) &&
           permissions_session_snapshot(&session, &generation) && generation &&
           task->parent_group->linux_session_principal == generation &&
           permissions_current_type() == session.user_type;
}
EXPORT_SYMBOL(xj380_kms_authenticated_session);

int xj380_kms_present_gop(void *context, const xj380_drm::Framebuffer &frame, uint64_t &completed_ns)
{
    if (!context) return -EINVAL;
    const auto    &target = *static_cast<const FrameBufferConfig *>(context);
    const uint64_t bytes  = uint64_t(target.pixels_per_scan_line) * target.vertical_resolution * 4;
    if (const int error = xj380_drm::present_gop(target, bytes, frame)) return error;
    asm volatile("sfence" ::: "memory");
    completed_ns = nanoTime();
    return 0;
}
EXPORT_SYMBOL(xj380_kms_present_gop);

int xj380_kms_register(uint32_t width, uint32_t height, const xj380_drm::Backend &backend, bool (*can_open)(),
                       bool implicit_master)
{
    xj380_drm::Mode mode{};
    if (!can_open || !backend.acquire || !backend.release || !backend.present ||
        !xj380_drm::fixed_mode(width, height, mode))
        return -EINVAL;
    DeviceOperation operation;
    Guard           lock;
    if (lock.error()) return lock.error();
    if (endpoint) return -EBUSY;
    auto *dir = vfs_open("/dev/dri");
    if (dir)
        vfs_close(dir);
    else if (vfs_mkdir("/dev/dri"))
        return -EIO;
    if (auto *existing = vfs_open("/dev/dri/card0"))
    {
        vfs_close(existing);
        return -EEXIST;
    }
    if (implicit_master)
    {
        if (const int result = xj380_kms_publish_info()) return result;
        write_serial_string("display DRM: platform discovery /sys/dev/char/226:0\n");
    }
    if (!prime_fsid)
    {
        int id = 0;
        if (const int result = vfs_regist_checked("kmsprime", &prime_callbacks, -1, 0x01021994, &id)) return result;
        __atomic_store_n(&prime_fsid, id, __ATOMIC_RELEASE);
    }
    int fsid = 0;
    if (const int result = vfs_regist_checked("xj380kms", &callbacks, -1, 0x01021994, &fsid)) return result;
    device_t registration{};
    registration.flag = 1;
    registration.type = DEVICE_STREAM;
    strcpy(registration.drive_name, "card0");
    if (regist_device("dri", registration) < 0) return -ENODEV;
    auto *node = vfs_open("/dev/dri/card0");
    if (!node) return -ENODEV;
    if (!card.initialize(width, height, backend))
    {
        vfs_close(node);
        return -EINVAL;
    }
    endpoint_handle = node->handle;
    authorized      = can_open;
    primary_master  = implicit_master;
    trace_budget    = implicit_master ? 48 : 0;
    node->fsid      = fsid;
    node->type      = file_stream;
    // Normal VFS checks still run. The per-open hook additionally requires
    // the selected session policy, irrespective of Linux credential aliases.
    node->mode = 0666;
    node->rdev = card_rdev;
    __atomic_store_n(&kms_fsid, fsid, __ATOMIC_RELEASE);
    __atomic_store_n(&endpoint, node, __ATOMIC_RELEASE);
    write_serial_fmt("display DRM: /dev/dri/card0 fixed mode %ux%u\n", width, height);
    return 0;
}
EXPORT_SYMBOL(xj380_kms_register);

bool xj380_kms_is_endpoint(vfs_node_t node)
{ return node && __atomic_load_n(&endpoint, __ATOMIC_ACQUIRE) == node; }

bool xj380_kms_is_file(vfs_node_t node)
{
    const auto fsid = __atomic_load_n(&kms_fsid, __ATOMIC_ACQUIRE);
    return node && fsid && node->fsid == fsid && !xj380_kms_is_endpoint(node);
}

int xj380_kms_open(vfs_node_t node, uint64_t flags, vfs_node_t *opened)
{
    if (!opened || !xj380_kms_is_endpoint(node)) return -ENODEV;
    *opened = nullptr;
    if (!authorized() || (flags & O_ACCMODE) != O_RDWR || (flags & (O_PATH | O_TRUNC))) return -EACCES;
    DeviceOperation operation;
    auto           *file   = static_cast<File *>(calloc(1, sizeof(File)));
    auto           *result = vfs_node_alloc(nullptr, "card0");
    if (!file || !result)
    {
        free(file);
        if (result)
        {
            free(result->name);
            free(result);
        }
        return -ENOMEM;
    }
    // OpenFile is noncopyable but trivially destructible; the VFS owns this allocation.
    new (file) File{};
    if (primary_master)
    {
        Guard lock;
        if (lock.error())
        {
            free(file);
            free(result->name);
            free(result);
            return lock.error();
        }
        if (card.claim_primary(file->flips))
            try_write_serial_fmt("display DRM: primary master pid=%llu\n",
                                 (unsigned long long)get_current_task()->parent_group->pid);
    }
    result->type   = file_stream | file_delete;
    result->fsid   = node->fsid;
    result->mode   = node->mode;
    result->owner  = node->owner;
    result->group  = node->group;
    result->rdev   = card_rdev;
    result->size   = uint64_t(-1);
    result->handle = file;
    *opened        = result;
    return 0;
}

static int kms_ioctl_impl(vfs_node_t node, uint32_t request, void *user)
{
    if (!xj380_kms_is_file(node)) return -ENOTTY;
    DeviceOperation operation;
    if (!authorized()) return -EACCES;
    auto &file = *static_cast<File *>(node->handle);
    switch (request)
    {
    case uapi::auth_magic: {
        Guard lock;
        if (lock.error()) return lock.error();
        // libdrm's drmIsMaster issues AUTH_MAGIC with magic 0. Non-master
        // must receive EACCES; ENOTTY would be interpreted as master. This
        // card issues no legacy magic IDs, so a master always gets EINVAL.
        return card.is_master(file.flips) ? -EINVAL : -EACCES;
    }
    case uapi::set_master:
    case uapi::drop_master: {
        Guard lock;
        if (lock.error()) return lock.error();
        if (request == uapi::set_master && permissions_modal_active()) return -EBUSY;
        return request == uapi::set_master ? card.set_master(file.flips) : card.drop_master(file.flips);
    }
    case uapi::set_connector_property: {
        uapi::SetConnectorProperty args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        return set_connector_property(file, args.connector, args.property, args.value);
    }
    case uapi::set_object_property: {
        uapi::SetObjectProperty args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        if (args.type != uapi::object_connector) return -ENOENT;
        return set_connector_property(file, args.object, args.property, args.value);
    }
    case uapi::set_crtc: {
        uapi::Crtc args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        if (args.id != crtc_id) return -ENOENT;
        if (args.x || args.y) return -EINVAL;
        if (args.mode_valid)
        {
            uint32_t connector = 0;
            if (args.connector_count != 1 || args.mode.hdisplay != card.mode().hdisplay ||
                args.mode.vdisplay != card.mode().vdisplay)
                return -EINVAL;
            if (!copy_in(&connector, args.connectors, sizeof(connector))) return -EFAULT;
            if (connector != connector_id) return -ENOENT;
        }
        Guard lock;
        if (lock.error()) return lock.error();
        return args.mode_valid ? present(file, args.framebuffer, false, 0) : card.clear_framebuffer(file.flips);
    }
    case uapi::cursor2: {
        uapi::Cursor2 args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        if (args.crtc != crtc_id) return -ENOENT;
        if (!args.flags || (args.flags & ~(uapi::cursor_bo | uapi::cursor_move))) return -EINVAL;
        Guard lock;
        if (lock.error()) return lock.error();
        if (!card.is_master(file.flips)) return -EACCES;
        // GOP has no hardware cursor plane. Disabling an already absent
        // plane is idempotent, including a combined BO | MOVE request.
        return (args.flags & uapi::cursor_bo) && !args.handle ? 0 : -EOPNOTSUPP;
    }
    case uapi::page_flip: {
        uapi::Flip args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        if (args.crtc != crtc_id) return -ENOENT;
        if ((args.flags & ~1U) || args.reserved) return -EINVAL;
        int result;
        {
            Guard lock;
            if (lock.error()) return lock.error();
            if (!card.is_master(file.flips)) return -EACCES;
            if (!card.current_framebuffer() || card.dpms() != Dpms::On) return -EINVAL;
            result = present(file, args.framebuffer, (args.flags & 1) != 0, args.cookie);
        }
        if (!result && (args.flags & 1)) poll_notify_readiness();
        return result;
    }
    case uapi::close_gem:
    case uapi::destroy_dumb:
    case uapi::remove_fb: {
        uint32_t id = 0;
        if (request == uapi::close_gem)
        {
            uapi::GemClose args{};
            if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
            if (args.pad) return -EINVAL;
            id = args.handle;
        }
        else if (!copy_in(&id, uint64_t(user), sizeof(id)))
            return -EFAULT;
        Guard lock;
        if (lock.error()) return lock.error();
        if (request == uapi::remove_fb)
        {
            auto *fb = find_fb(file, id);
            if (!fb) return -ENOENT;
            if (card.is_master(file.flips) && card.current_framebuffer() == id) card.clear_framebuffer(file.flips);
            release_buffer(file, *fb->buffer);
            *fb = {};
        }
        else
        {
            auto *buffer = find_buffer(file, id);
            if (!buffer) return -ENOENT;
            buffer->handle = 0;
            release_buffer(file, *buffer);
        }
        return 0;
    }
    case uapi::prime_handle_to_fd: return export_prime(file, user);
    case uapi::prime_fd_to_handle: return import_prime(file, user);
    default: break;
    }

    // Queries and publication of new IDs may copy to user space under the
    // card gate. Take the VM gate first, in the same order as mmap.
    MmOperationScope memory;
    switch (request)
    {
    case uapi::version: {
        uapi::Version args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        const auto string_out = [](uint64_t address, uint64_t &capacity, const char *value) {
            const size_t length = strlen(value);
            if (capacity && !copy_out(address, value, MIN(capacity, length))) return false;
            capacity = length;
            return true;
        };
        args.major = 1;
        args.minor = args.patch = args.pad = 0;
        if (!string_out(args.name, args.name_bytes, "xj380") || !string_out(args.date, args.date_bytes, "20261219") ||
            !string_out(args.description, args.description_bytes, "XJ380 fixed-mode DRM"))
            return -EFAULT;
        return write_out(user, args);
    }
    case uapi::cap:
    case uapi::client_cap: {
        uapi::Capability args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        if (request == uapi::client_cap)
        {
            if (args.value > 1 || (args.id != 2 && args.id != 4)) return -EINVAL;
            Guard lock;
            if (lock.error()) return lock.error();
            if (args.id == 2) file.universal = args.value;
            return 0;
        }
        switch (args.id)
        {
        case 1:
        case 4:
        case 6:
        case 0x12: args.value = 1; break; // dumb, shadow, monotonic, CRTC event
        case 3: args.value = 24; break;
        case uapi::cap_prime: args.value = uapi::prime_import | uapi::prime_export; break;
        case 7:
        case 8:
        case 9:
        case 0x10:
        case 0x11:
        case 0x15: args.value = 0; break;
        default: return -EINVAL;
        }
        return write_out(user, args);
    }
    case uapi::resources: {
        uapi::Resources args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        uint32_t ids[slots];
        uint32_t count = 0;
        {
            Guard lock;
            if (lock.error()) return lock.error();
            for (const auto &fb : file.framebuffers)
                if (fb.id) ids[count++] = fb.id;
        }
        if ((count && args.fbs >= count && !copy_out(args.fb_ids, ids, count * sizeof(uint32_t))) ||
            !write_one(args.crtc_ids, args.crtcs, crtc_id) ||
            !write_one(args.connector_ids, args.connectors, connector_id) ||
            !write_one(args.encoder_ids, args.encoders, encoder_id))
            return -EFAULT;
        args.fbs   = count;
        args.crtcs = args.connectors = args.encoders = 1;
        args.min_width = args.min_height = 1;
        args.max_width                   = card.mode().hdisplay;
        args.max_height                  = card.mode().vdisplay;
        return write_out(user, args);
    }
    case uapi::get_connector: {
        uapi::Connector args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        if (args.id != connector_id) return -ENOENT;
        if (!write_one(args.modes, args.mode_count, card.mode()) ||
            !write_one(args.encoder_ids, args.encoder_count, encoder_id))
            return -EFAULT;
        args.mode_count = args.encoder_count = args.type_id = args.connection = args.subpixel = 1;
        if (const int error = write_connector_properties(args.properties, args.values, args.property_count))
            return error;
        args.property_count            = 1;
        args.pad                       = 0;
        args.encoder                   = encoder_id;
        args.type                      = 15; // DRM_MODE_CONNECTOR_VIRTUAL
        args.mm_width                  = card.mode().hdisplay * 264 / 1000;
        args.mm_height                 = card.mode().vdisplay * 264 / 1000;
        return write_out(user, args);
    }
    case uapi::get_encoder: {
        uapi::Encoder args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        if (args.id != encoder_id) return -ENOENT;
        args = {encoder_id, 5, crtc_id, 1, 0};
        return write_out(user, args);
    }
    case uapi::get_crtc: {
        uapi::Crtc args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        if (args.id != crtc_id) return -ENOENT;
        {
            Guard lock;
            if (lock.error()) return lock.error();
            args.framebuffer = card.is_master(file.flips) ? card.current_framebuffer() : 0;
            args.mode_valid  = card.current_framebuffer() != 0;
        }
        args.x = args.y = args.gamma_size = 0;
        args.mode                         = card.mode();
        return write_out(user, args);
    }
    case uapi::get_planes: {
        uapi::PlaneResources args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        Guard lock;
        if (lock.error()) return lock.error();
        bool expose = file.universal;
        if (expose && !write_one(args.ids, args.count, primary_plane)) return -EFAULT;
        args.count = expose;
        args.pad   = 0;
        return write_out(user, args);
    }
    case uapi::get_plane: {
        uapi::Plane args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        if (args.id != primary_plane) return -ENOENT;
        Guard lock;
        if (lock.error()) return lock.error();
        if (!file.universal) return -ENOENT;
        constexpr uint32_t formats[] = {xrgb8888, argb8888, xbgr8888, abgr8888};
        if (args.formats >= 4 && !copy_out(args.format_ids, formats, sizeof(formats))) return -EFAULT;
        args.crtc           = card.current_framebuffer() ? crtc_id : 0;
        args.framebuffer    = card.is_master(file.flips) ? card.current_framebuffer() : 0;
        args.gamma_size     = 0;
        args.possible_crtcs = 1;
        args.formats        = 4;
        return write_out(user, args);
    }
    case uapi::get_properties: {
        uapi::Properties args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        const bool connector = args.object == connector_id && args.type == uapi::object_connector;
        if (!(connector || (args.object == crtc_id && args.type == uapi::object_crtc) ||
              (args.object == primary_plane && args.type == uapi::object_plane)))
            return -ENOENT;
        if (connector)
            if (const int error = write_connector_properties(args.ids, args.values, args.count)) return error;
        args.count = connector ? 1 : 0;
        args.pad   = 0;
        return write_out(user, args);
    }
    case uapi::get_property: {
        uapi::Property args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        if (args.id != dpms_property) return -ENOENT;
        constexpr uint64_t values[] = {0, 1, 2, 3};
        constexpr uapi::PropertyEnum enums[] = {{0, "On"}, {1, "Standby"}, {2, "Suspend"}, {3, "Off"}};
        constexpr uint32_t count = sizeof(values) / sizeof(values[0]);
        if ((args.value_count >= count && !copy_out(args.values, values, sizeof(values))) ||
            (args.enum_count >= count && !copy_out(args.enums, enums, sizeof(enums))))
            return -EFAULT;
        args.flags = uapi::property_enum;
        memset(args.name, 0, sizeof(args.name));
        memcpy(args.name, "DPMS", sizeof("DPMS"));
        args.value_count = args.enum_count = count;
        return write_out(user, args);
    }
    case uapi::create_dumb: {
        uapi::DumbCreate args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        Guard lock;
        if (lock.error()) return lock.error();
        return create_buffer(file, args, user);
    }
    case uapi::map_dumb: {
        uapi::DumbMap args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        Guard lock;
        if (lock.error()) return lock.error();
        if (!find_buffer(file, args.handle)) return -ENOENT;
        args.offset = uint64_t(args.handle) * map_stride;
        args.pad    = 0;
        return write_out(user, args);
    }
    case uapi::add_fb: {
        uapi::AddFb args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        if (args.bpp != 32 || (args.depth != 24 && args.depth != 32)) return -EINVAL;
        Guard lock;
        if (lock.error()) return lock.error();
        return add_frame(file, args.handle,
                         {args.width, args.height, args.pitch, 0, args.depth == 24 ? xrgb8888 : argb8888}, args, user);
    }
    case uapi::add_fb2: {
        uapi::AddFb2 args{};
        if (!copy_in(&args, uint64_t(user), sizeof(args))) return -EFAULT;
        if (args.flags || args.modifiers[0]) return -EINVAL;
        for (unsigned i = 1; i < 4; ++i)
            if (args.handles[i] || args.pitches[i] || args.offsets[i] || args.modifiers[i]) return -EINVAL;
        Guard lock;
        if (lock.error()) return lock.error();
        return add_frame(file, args.handles[0],
                         {args.width, args.height, args.pitches[0], args.offsets[0], args.format}, args, user);
    }
    default: return -ENOTTY;
    }
}

int xj380_kms_ioctl(vfs_node_t node, uint32_t request, void *user)
{
    const int  result = kms_ioctl_impl(node, request, user);
    // The initial query burst is not useful here. Observe the buffer and
    // present path, plus DRM requests that our legacy card cannot implement.
    const bool frame_command = request == uapi::create_dumb || request == uapi::map_dumb || request == uapi::add_fb ||
                               request == uapi::add_fb2 || request == uapi::set_crtc || request == uapi::page_flip ||
                               request == uapi::prime_handle_to_fd || request == uapi::prime_fd_to_handle ||
                               request == uapi::set_object_property || request == uapi::set_connector_property ||
                               request == uapi::cursor2;
    if ((frame_command || (result == -ENOTTY && ((request >> 8) & 0xff) == 'd')) && trace_command())
        try_write_serial_fmt("[kms-first-frame] ioctl=%08x result=%d\n", request, result);
    return result;
}
