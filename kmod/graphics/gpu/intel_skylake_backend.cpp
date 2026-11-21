#include "intel_skylake_backend.h"

extern void      write_serial_fmt(const char *, ...);
extern "C" void *malloc(__SIZE_TYPE__);
extern "C" void  free(void *);
extern "C" void *memcpy(void *, const void *, __SIZE_TYPE__);
extern "C" int   memcmp(const void *, const void *, __SIZE_TYPE__);

namespace gpu {
namespace {
struct Region
{
    uint32_t sx, sy, dx, dy, width, height;
};

Region clip(const G2DDriverOperation &op)
{
    const auto &dst = *static_cast<const IntelSurface *>(op.dst);
    const auto *src = op.type == G2D_OP_FILL ? nullptr : static_cast<const IntelSurface *>(op.src);
    int64_t     sx = src ? op.rect.x : 0, sy = src ? op.rect.y : 0;
    int64_t     dx = src ? op.dst_x : op.rect.x, dy = src ? op.dst_y : op.rect.y;
    int64_t     width = op.rect.width, height = op.rect.height;
    if (src)
    {
        if (sx < 0)
        {
            width += sx;
            dx    -= sx;
            sx     = 0;
        }
        if (sy < 0)
        {
            height += sy;
            dy     -= sy;
            sy      = 0;
        }
    }
    if (dx < 0)
    {
        width += dx;
        sx    -= dx;
        dx     = 0;
    }
    if (dy < 0)
    {
        height += dy;
        sy     -= dy;
        dy      = 0;
    }
    if (width > int64_t(dst.desc.width) - dx) width = int64_t(dst.desc.width) - dx;
    if (height > int64_t(dst.desc.height) - dy) height = int64_t(dst.desc.height) - dy;
    if (src)
    {
        if (width > int64_t(src->desc.width) - sx) width = int64_t(src->desc.width) - sx;
        if (height > int64_t(src->desc.height) - sy) height = int64_t(src->desc.height) - sy;
    }
    if (width <= 0 || height <= 0) return {};
    return {uint32_t(sx), uint32_t(sy), uint32_t(dx), uint32_t(dy), uint32_t(width), uint32_t(height)};
}

} // namespace

G2DStatus SkylakeBackend::initialize(const GpuPciDevice &pci, const IntelRegisterIo *transport)
{
    if (checked_ || device_.healthy() || pending_.sequence) return G2D_BUSY;
    G2DStatus result = device_.start(pci, transport);
    write_serial_fmt("gpu skylake: device start status=%d\n", int(result));
    if (result != G2D_OK)
    {
        write_serial_fmt("gpu skylake: BCS self-test skipped reason=device-start status=%d\n", int(result));
        stop();
        return result;
    }
    result = self_test();
    checked_ = result == G2D_OK;
    write_serial_fmt("gpu skylake: Gen9 BCS self-test status=%d\n", int(result));
    if (result != G2D_OK) stop();
    return result;
}

G2DStatus SkylakeBackend::install()
{
    if (!checked_ || !device_.healthy()) return G2D_DEVICE_LOST;
    const G2DDriverDesc desc{G2D_DRIVER_ABI_VERSION_3, sizeof(G2DDriverDesc), "Intel Skylake BLT",
                             G2D_CAP_FILL | G2D_CAP_BLIT};
    const G2DDriverOps3 ops{
        G2D_DRIVER_ABI_VERSION_3,
        sizeof(G2DDriverOps3),
        {G2D_DRIVER_ABI_VERSION, sizeof(G2DDriverOps), query, create, release, upload, download, submit, poll, quiesce},
        batch,
        nullptr
    };
    return g2d_register_driver3(&desc, &ops, this);
}

G2DStatus SkylakeBackend::query(void *context, const G2DCommand *command)
{
    auto &self = *static_cast<SkylakeBackend *>(context);
    if (!self.checked_ || !self.device_.healthy()) return G2D_DEVICE_LOST;
    if (!command || command->struct_size < sizeof(*command)) return G2D_INVALID;
    if ((command->type != G2D_OP_FILL && command->type != G2D_OP_BLIT) || command->mode != 0 ||
        command->alpha_threshold > 255)
        return G2D_UNSUPPORTED;
    G2DSurfaceDesc dst{}, src{};
    if (g2d_surface_describe(command->dst, &dst) != G2D_OK) return G2D_INVALID;
    if (!SkylakeGpu::supports_surface(dst)) return G2D_UNSUPPORTED;
    if (command->type == G2D_OP_BLIT)
    {
        if (g2d_surface_describe(command->src, &src) != G2D_OK) return G2D_INVALID;
        if (!SkylakeGpu::supports_surface(src) || src.format != dst.format) return G2D_UNSUPPORTED;
    }
    return G2D_OK;
}

G2DStatus SkylakeBackend::configure_display(const G2DSurfaceDesc &desc, uint64_t aperture_physical)
{
    if (!checked_ || !device_.healthy()) return G2D_DEVICE_LOST;
    return device_.configure_display(desc, aperture_physical);
}

G2DStatus SkylakeBackend::install_display()
{
    if (!checked_ || !device_.healthy()) return G2D_DEVICE_LOST;
    if (!device_.display_configured()) return G2D_UNSUPPORTED;
    const G2DDisplayOps ops{G2D_DISPLAY_ABI_VERSION, sizeof(G2DDisplayOps), present, nullptr};
    return g2d_register_display(this, &ops);
}

G2DStatus SkylakeBackend::present(void *context, void *object, const G2DSurfaceDesc *desc)
{
    auto &self    = *static_cast<SkylakeBackend *>(context);
    auto *surface = static_cast<IntelSurface *>(object);
    if (!desc || !self.device_.owns(surface)) return G2D_INVALID;
    if (desc->width != surface->desc.width || desc->height != surface->desc.height ||
        desc->format != surface->desc.format || desc->alpha_mode != surface->desc.alpha_mode ||
        desc->stride_bytes != surface->desc.stride_bytes)
        return G2D_INVALID;
    if (self.pending_.sequence) return G2D_BUSY;
    return self.device_.present(surface);
}

G2DStatus SkylakeBackend::create(void *context, const G2DSurfaceDesc *desc, void **object)
{
    if (!object) return G2D_INVALID;
    *object = nullptr;
    if (!desc) return G2D_INVALID;
    IntelSurface   *surface{};
    const G2DStatus result = static_cast<SkylakeBackend *>(context)->device_.create(*desc, &surface);
    if (result == G2D_OK) *object = surface;
    return result;
}

void SkylakeBackend::release(void *context, void *object)
{
    auto &self = *static_cast<SkylakeBackend *>(context);
    // stop() may already have retired all native objects after proving DMA idle.
    // Pointer membership is checked without dereferencing a retired ABI handle.
    if (self.device_.owns(static_cast<IntelSurface *>(object)))
        self.device_.release(static_cast<IntelSurface *>(object));
}

G2DStatus SkylakeBackend::upload(void *context, void *object, const G2DSurfaceView *view)
{
    return view ? static_cast<SkylakeBackend *>(context)->device_.upload(static_cast<IntelSurface *>(object), *view)
                : G2D_INVALID;
}

G2DStatus SkylakeBackend::download(void *context, void *object, const G2DRect *rect, G2DSurfaceView *view)
{
    return rect && view ? static_cast<SkylakeBackend *>(context)->device_.download(static_cast<IntelSurface *>(object),
                                                                                   *rect, *view)
                        : G2D_INVALID;
}

G2DStatus SkylakeBackend::scratch(uint32_t format, uint32_t width, uint32_t height)
{
    auto *&previous = scratch_[format == G2D_BGRA8888 ? 1 : 0];
    if (previous && previous->desc.width >= width && previous->desc.height >= height) return G2D_OK;
    IntelSurface        *replacement{};
    const G2DSurfaceDesc desc{width, height, uint64_t(width) * 4, format, G2D_ALPHA_STRAIGHT};
    G2DStatus            result = device_.create(desc, &replacement);
    if (result != G2D_OK) return result;
    result = device_.release(previous);
    if (result != G2D_OK) return result;
    previous = replacement;
    return G2D_OK;
}

G2DStatus SkylakeBackend::encode(const G2DDriverOperation *operations, uint32_t count, G2DDriverFence ticket)
{
    if (!device_.healthy()) return G2D_DEVICE_LOST;
    if (pending_.sequence) return G2D_BUSY;
    if (!operations || !count || count > G2D_MAX_COMMANDS) return G2D_INVALID;
    uint32_t width[2]{}, height[2]{};
    // Validate the entire batch and materialize all scratch before publication.
    // No later allocation/rejection may expose a prefix of a client frame.
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto &op = operations[i];
        if (op.struct_size < sizeof(op) || !device_.owns(static_cast<IntelSurface *>(op.dst))) return G2D_INVALID;
        if ((op.type != G2D_OP_FILL && op.type != G2D_OP_BLIT) || op.mode || op.alpha_threshold > 255)
            return G2D_UNSUPPORTED;
        auto &dst = *static_cast<IntelSurface *>(op.dst);
        if (op.type == G2D_OP_BLIT)
        {
            if (!device_.owns(static_cast<IntelSurface *>(op.src))) return G2D_INVALID;
            if (static_cast<IntelSurface *>(op.src)->desc.format != dst.desc.format) return G2D_UNSUPPORTED;
        }
        const Region area = clip(op);
        if (op.type == G2D_OP_BLIT && op.dst == op.src && area.width && area.height)
        {
            const uint32_t f = dst.desc.format == G2D_BGRA8888 ? 1 : 0;
            if (width[f] < area.width) width[f] = area.width;
            if (height[f] < area.height) height[f] = area.height;
        }
    }
    // A same-surface Gen9 copy expands to two ten-DWord BLTs plus two
    // five-DWord barriers; reserve the full worst-case before the sole tail write.
    const uint32_t capacity = count * 40 + 2;
    auto          *words    = static_cast<uint32_t *>(malloc(uint64_t(capacity) * 4));
    if (!words) return G2D_NO_MEMORY;
    G2DStatus result = G2D_OK;
    for (uint32_t f = 0; f < 2 && result == G2D_OK; ++f)
        if (width[f]) result = scratch(f ? G2D_BGRA8888 : G2D_RGBA8888, width[f], height[f]);
    IntelBltEncoder encoder(IntelGeneration::Skylake, words, capacity);
    for (uint32_t i = 0; i < count && result == G2D_OK; ++i)
    {
        const auto  &op   = operations[i];
        auto        &dst  = *static_cast<IntelSurface *>(op.dst);
        const Region area = clip(op);
        if (!area.width || !area.height) continue;
        if (op.type == G2D_OP_FILL)
            result = encoder.fill(dst.linear, {int32_t(area.dx), int32_t(area.dy), area.width, area.height}, op.color);
        else
        {
            auto   *src = static_cast<IntelSurface *>(op.src);
            G2DRect source{int32_t(area.sx), int32_t(area.sy), area.width, area.height};
            if (src == &dst)
            {
                src    = scratch_[dst.desc.format == G2D_BGRA8888 ? 1 : 0];
                result = encoder.copy(src->linear, 0, 0, dst.linear, source);
                if (result == G2D_OK) result = encoder.blt_barrier();
                source.x = source.y = 0;
            }
            if (result == G2D_OK) result = encoder.copy(dst.linear, area.dx, area.dy, src->linear, source);
        }
        if (result == G2D_OK) result = encoder.blt_barrier();
    }
    if (result == G2D_OK) result = encoder.finish(false);
    if (result == G2D_OK) result = device_.submit(words, encoder.count(), ticket);
    if (result == G2D_OK || result == G2D_PENDING) pending_ = ticket;
    free(words);
    return result;
}

G2DStatus SkylakeBackend::submit(void *context, const G2DDriverOperation *operation, G2DDriverFence ticket)
{
    return static_cast<SkylakeBackend *>(context)->encode(operation, 1, ticket);
}

G2DStatus SkylakeBackend::batch(void *context, const G2DDriverOperation *operations, uint32_t count,
                                G2DDriverFence ticket)
{
    return static_cast<SkylakeBackend *>(context)->encode(operations, count, ticket);
}

G2DStatus SkylakeBackend::poll(void *context, G2DDriverFence ticket)
{
    auto     &self   = *static_cast<SkylakeBackend *>(context);
    G2DStatus result = self.device_.poll(ticket);
    if (result == G2D_OK && ticket.device_generation == self.pending_.device_generation &&
        ticket.sequence == self.pending_.sequence)
        self.pending_ = {};
    return result;
}

G2DStatus SkylakeBackend::quiesce(void *context)
{
    return static_cast<SkylakeBackend *>(context)->stop();
}

G2DStatus SkylakeBackend::stop()
{
    checked_         = false;
    G2DStatus result = device_.stop();
    if (result == G2D_OK)
    {
        scratch_[0] = scratch_[1] = nullptr;
        pending_                  = {};
    }
    return result;
}

G2DStatus SkylakeBackend::self_test()
{
    uint64_t sequence = 0;
    for (uint32_t format = G2D_RGBA8888; format <= G2D_BGRA8888; ++format)
    {
        const G2DSurfaceDesc desc{23, 17, 23 * 4 + 12, format, G2D_ALPHA_STRAIGHT};
        uint8_t              input[(23 * 4 + 12) * 17], expected[sizeof(input)], observed[sizeof(input)];
        for (uint32_t i = 0; i < sizeof(input); ++i)
        {
            input[i]    = uint8_t(i * 37 + i / 23);
            expected[i] = observed[i] = uint8_t(i * 13 + i / 17);
        }
        G2DSurfaceView source{desc, input, sizeof(input), G2D_ACCESS_READ_WRITE};
        G2DSurfaceView reference{desc, expected, sizeof(expected), G2D_ACCESS_READ_WRITE};
        G2DSurfaceView output{desc, observed, sizeof(observed), G2D_ACCESS_READ_WRITE};
        IntelSurface  *src{}, *dst{};
        G2DStatus      result = device_.create(desc, &src);
        if (result == G2D_OK) result = device_.create(desc, &dst);
        if (result == G2D_OK) result = device_.upload(src, source);
        if (result == G2D_OK) result = device_.upload(dst, reference);
        G2DDriverOperation operations[3]{
            {sizeof(G2DDriverOperation), G2D_OP_FILL, 0, dst, nullptr, {-3, 2, 16, 12}, 0,  0, {207, 51, 99, 128}, 0},
            {sizeof(G2DDriverOperation), G2D_OP_BLIT, 0, dst, src,     {2, -2, 31, 17}, -5, 6, {},                 0},
            {sizeof(G2DDriverOperation), G2D_OP_BLIT, 0, dst, dst,     {1, 3, 15, 9},   4,  5, {},                 0}
        };
        for (const auto &op : operations)
        {
            G2DOperation cpu{op.type,           op.mode,  &reference, op.src == dst ? &reference : &source,
                             op.rect,           op.dst_x, op.dst_y,   op.color,
                             op.alpha_threshold};
            if (result == G2D_OK) result = g2d_execute(&cpu);
        }
        const G2DDriverFence ticket{~uint64_t(75), ++sequence};
        if (result == G2D_OK) result = encode(operations, 3, ticket);
        if (result == G2D_OK || result == G2D_PENDING) result = device_.wait(ticket);
        if (result == G2D_OK) pending_ = {};
        if (result == G2D_OK) result = device_.download(dst, {0, 0, desc.width, desc.height}, output);
        if (result == G2D_OK && memcmp(expected, observed, sizeof(expected))) result = G2D_DEVICE_LOST;
        if (result == G2D_OK) result = device_.release(src);
        if (result == G2D_OK) result = device_.release(dst);
        if (result != G2D_OK) return result; // stop() owns cleanup, with faulted DMA still pinned.
    }
    return G2D_OK;
}
} // namespace gpu
