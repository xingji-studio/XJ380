#include "vmware_backend.h"
#include <efi/fbc.h>
#include <openxj380/socket.h>

extern "C" void *malloc(__SIZE_TYPE__);
extern "C" void  free(void *);
extern void      write_serial_fmt(const char *, ...);

namespace gpu {
namespace {
struct Region
{
    uint32_t sx, sy, dx, dy, width, height;
};

Region clip(const G2DDriverOperation &op)
{
    const auto &dst = *static_cast<SvgaGuestSurface *>(op.dst);
    const auto *src = static_cast<SvgaGuestSurface *>(op.src);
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

bool pixel_program(const G2DDriverOperation &op)
{
    return op.type != G2D_OP_BLIT || op.mode != G2D_COPY_RGBA;
}

bool supported_layout(const G2DSurfaceDesc &desc)
{
    return desc.width && desc.height && desc.width <= 8192 && desc.height <= 8192 &&
           uint64_t(desc.width) * desc.height <= 8U * 1024 * 1024 &&
           (desc.format == G2D_RGBA8888 || desc.format == G2D_BGRA8888);
}

uint32_t *copy_region(uint32_t *words, SvgaGuestSurface &dst, uint32_t dx, uint32_t dy, SvgaGuestSurface &src,
                      uint32_t sx, uint32_t sy, uint32_t width, uint32_t height)
{
    return SvgaGuest::copy_words(words, dst, dx, dy, src, {int32_t(sx), int32_t(sy), width, height});
}
} // namespace

G2DStatus VmwareBackend::initialize(const GpuPciDevice &pci)
{
    const auto *framebuffer = static_cast<const FrameBufferConfig *>(OpenXJ380Socket_FramebufferConfig());
    if (!framebuffer) return G2D_UNSUPPORTED;
    return initialize(pci, framebuffer->horizontal_resolution, framebuffer->vertical_resolution);
}

G2DStatus VmwareBackend::initialize(const GpuPciDevice &pci, uint32_t width, uint32_t height)
{
    G2DStatus status = transport_.start(pci, width, height);
    if (status == G2D_OK) status = guest_.initialize(transport_);
    if (status == G2D_OK) status = pixels_.initialize(guest_);
    if (status == G2D_OK) status = self_test();
    checked_ = status == G2D_OK && guest_.healthy();
    if (!checked_)
    {
        stop();
        return status == G2D_OK ? G2D_DEVICE_LOST : status;
    }
    return G2D_OK;
}

G2DStatus VmwareBackend::install()
{
    if (!checked_ || !healthy()) return G2D_UNSUPPORTED;
    const G2DDriverDesc desc{G2D_DRIVER_ABI_VERSION_3, sizeof(G2DDriverDesc), "vmware-svga-dx",
                             G2D_CAP_FILL | G2D_CAP_BLIT | G2D_CAP_COMPOSITE};
    const G2DDriverOps  single{
        G2D_DRIVER_ABI_VERSION, sizeof(G2DDriverOps), query, create, release, upload, download, submit, poll, quiesce};
    const G2DDriverOps3 ops{G2D_DRIVER_ABI_VERSION_3, sizeof(G2DDriverOps3), single, batch, upload_region};
    return g2d_register_driver3(&desc, &ops, this);
}

G2DStatus VmwareBackend::restart()
{
    if (checked_ || display_installed_) return G2D_BUSY;
    G2DStatus status = transport_.restart();
    if (status == G2D_OK) status = guest_.restart(transport_);
    if (status == G2D_OK) status = pixels_.initialize(guest_);
    if (status == G2D_OK) status = self_test();
    checked_ = status == G2D_OK && guest_.healthy();
    if (!checked_)
    {
        stop();
        return status == G2D_OK ? G2D_DEVICE_LOST : status;
    }
    return G2D_OK;
}

G2DStatus VmwareBackend::query(void *context, const G2DCommand *command)
{
    if (!static_cast<VmwareBackend *>(context)->healthy()) return G2D_DEVICE_LOST;
    if (!command ||
        (command->type != G2D_OP_FILL && command->type != G2D_OP_BLIT && command->type != G2D_OP_COMPOSITE) ||
        (command->type == G2D_OP_BLIT && command->mode > G2D_COPY_RGB_ZERO_ALPHA) ||
        (command->type == G2D_OP_COMPOSITE && command->mode > G2D_BLEND_LEGACY_PEEK))
        return G2D_UNSUPPORTED;
    G2DSurfaceDesc dst{}, src{};
    if (g2d_surface_describe(command->dst, &dst) != G2D_OK) return G2D_INVALID;
    if (!supported_layout(dst)) return G2D_UNSUPPORTED;
    if (command->type != G2D_OP_FILL)
    {
        if (g2d_surface_describe(command->src, &src) != G2D_OK) return G2D_INVALID;
        if (!supported_layout(src)) return G2D_UNSUPPORTED;
        if (command->type == G2D_OP_COMPOSITE &&
            (src.alpha_mode != G2D_ALPHA_STRAIGHT || dst.alpha_mode != G2D_ALPHA_STRAIGHT))
            return G2D_UNSUPPORTED;
    }
    return G2D_OK;
}

G2DStatus VmwareBackend::create(void *context, const G2DSurfaceDesc *desc, void **object)
{
    if (!desc || !object) return G2D_INVALID;
    *object                   = nullptr;
    SvgaGuestSurface *surface = nullptr;
    G2DStatus         status  = static_cast<VmwareBackend *>(context)->guest_.create(*desc, &surface);
    if (status == G2D_OK) *object = surface;
    return status;
}

void VmwareBackend::release(void *context, void *object)
{
    auto     &self   = *static_cast<VmwareBackend *>(context);
    G2DStatus status = self.guest_.release(static_cast<SvgaGuestSurface *>(object));
    if (status != G2D_OK)
    {
        write_serial_fmt("gpu svga: release status=%d; retaining published DMA\n", int(status));
        self.stop();
    }
}

G2DStatus VmwareBackend::upload(void *context, void *object, const G2DSurfaceView *view)
{
    return view ? static_cast<VmwareBackend *>(context)->guest_.upload(static_cast<SvgaGuestSurface *>(object), *view)
                : G2D_INVALID;
}

G2DStatus VmwareBackend::upload_region(void *context, void *object, const G2DSurfaceView *view,
                                       const G2DRect *region)
{
    return view && region
               ? static_cast<VmwareBackend *>(context)->guest_.upload_region(static_cast<SvgaGuestSurface *>(object),
                                                                              *view, *region)
               : G2D_INVALID;
}

G2DStatus VmwareBackend::download(void *context, void *object, const G2DRect *rect, G2DSurfaceView *view)
{
    return rect && view ? static_cast<VmwareBackend *>(context)->guest_.download(
                              static_cast<SvgaGuestSurface *>(object), *rect, *view)
                        : G2D_INVALID;
}

G2DStatus VmwareBackend::scratch(uint32_t width, uint32_t height, unsigned slot)
{
    if (uint64_t(width) * height > 8U * 1024 * 1024) return G2D_UNSUPPORTED;
    auto *&surface = scratch_[slot];
    if (surface && surface->desc.width >= width && surface->desc.height >= height) return G2D_OK;
    const G2DSurfaceDesc desc{width, height, uint64_t(width) * 4, G2D_RGBA8888, G2D_ALPHA_STRAIGHT};
    SvgaGuestSurface    *replacement = nullptr;
    G2DStatus            status      = guest_.create(desc, &replacement);
    if (status != G2D_OK) return status;
    status = guest_.release(surface);
    if (status != G2D_OK)
    {
        guest_.release(replacement);
        return status;
    }
    surface = replacement;
    return G2D_OK;
}

G2DStatus VmwareBackend::encode(const G2DDriverOperation *operations, uint32_t count, G2DDriverFence ticket)
{
    if (!healthy()) return G2D_DEVICE_LOST;
    if (!operations || !count || count > G2D_MAX_COMMANDS) return G2D_INVALID;
    uint32_t widths[2]{}, heights[2]{};
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto &op = operations[i];
        if (op.struct_size < sizeof(op) || !op.dst ||
            (op.type != G2D_OP_FILL && (!op.src || (op.type != G2D_OP_BLIT && op.type != G2D_OP_COMPOSITE))) ||
            (op.type == G2D_OP_BLIT && op.mode > G2D_COPY_RGB_ZERO_ALPHA) ||
            (op.type == G2D_OP_COMPOSITE && op.mode > G2D_BLEND_LEGACY_PEEK))
            return G2D_UNSUPPORTED;
        Region region = clip(op);
        if (op.type == G2D_OP_FILL || !region.width || !region.height) continue;
        // Independent snapshots preserve the CPU's same-surface/overlap semantics.
        unsigned slots = pixel_program(op) && op.src == op.dst ? 2 : 1;
        if (!pixel_program(op) && op.src != op.dst) continue;
        for (unsigned slot = 0; slot < slots; ++slot)
        {
            if (widths[slot] < region.width) widths[slot] = region.width;
            if (heights[slot] < region.height) heights[slot] = region.height;
        }
    }
    // Prepare the whole batch before writing any client GPU resource. Rejections
    // may only change private scratch/constants and retain no client references.
    auto *storage = static_cast<uint32_t *>(malloc(uint64_t(count) * 96 * 4));
    if (!storage) return G2D_NO_MEMORY;
    G2DStatus status = G2D_OK;
    for (unsigned slot = 0; slot < 2 && status == G2D_OK; ++slot)
        if (widths[slot]) status = scratch(widths[slot], heights[slot], slot);
    uint32_t *words     = storage;
    bool      constants = false;
    for (uint32_t i = 0; i < count && status == G2D_OK; ++i)
    {
        const auto &op     = operations[i];
        auto       &dst    = *static_cast<SvgaGuestSurface *>(op.dst);
        auto       *src    = static_cast<SvgaGuestSurface *>(op.src);
        Region      region = clip(op);
        if (!region.width || !region.height) continue;
        if (op.type == G2D_OP_FILL)
        {
            status    = pixels_.constants(i, op, 0, 0, region.dx, region.dy);
            words     = pixels_.draw(words, i, dst, pixels_.dummy(), pixels_.dummy(),
                                     {int32_t(region.dx), int32_t(region.dy), region.width, region.height});
            constants = true;
        }
        else if (pixel_program(op))
        {
            words = copy_region(words, *scratch_[0], 0, 0, dst, region.dx, region.dy, region.width, region.height);
            if (src == &dst)
            {
                src       = scratch_[1];
                words     = copy_region(words, *src, 0, 0, dst, region.sx, region.sy, region.width, region.height);
                region.sx = region.sy = 0;
            }
            status    = pixels_.constants(i, op, region.sx, region.sy, region.dx, region.dy);
            words     = pixels_.draw(words, i, dst, *src, *scratch_[0],
                                     {int32_t(region.dx), int32_t(region.dy), region.width, region.height});
            constants = true;
        }
        else if (src == &dst)
        {
            words = copy_region(words, *scratch_[0], 0, 0, dst, region.sx, region.sy, region.width, region.height);
            words = copy_region(words, dst, region.dx, region.dy, *scratch_[0], 0, 0, region.width, region.height);
        }
        else
            words =
                copy_region(words, dst, region.dx, region.dy, *src, region.sx, region.sy, region.width, region.height);
    }
    if (status == G2D_OK && constants) status = pixels_.upload_constants();
    if (status == G2D_OK)
    {
        // Even an entirely clipped batch needs an ordered ticket.
        if (words == storage)
        {
            *words++ = 1157;
            *words++ = 4;
            *words++ = uint32_t(-1);
        }
        status = transport_.submit_context(storage, uint32_t(words - storage), 1, ticket, true);
    }
    free(storage);
    return status;
}

G2DStatus VmwareBackend::submit(void *context, const G2DDriverOperation *op, G2DDriverFence ticket)
{
    return static_cast<VmwareBackend *>(context)->encode(op, 1, ticket);
}

G2DStatus VmwareBackend::batch(void *context, const G2DDriverOperation *ops, uint32_t count, G2DDriverFence ticket)
{
    return static_cast<VmwareBackend *>(context)->encode(ops, count, ticket);
}

G2DStatus VmwareBackend::poll(void *context, G2DDriverFence ticket)
{
    return static_cast<VmwareBackend *>(context)->transport_.poll(ticket);
}

G2DStatus VmwareBackend::configure_display(uint32_t width, uint32_t height)
{
    if (!checked_ || !healthy()) return G2D_DEVICE_LOST;
    if (display_installed_) return G2D_BUSY;
    return width == display_width() && height == display_height() ? G2D_OK : G2D_UNSUPPORTED;
}

G2DStatus VmwareBackend::install_display()
{
    if (!checked_ || !healthy()) return G2D_DEVICE_LOST;
    const G2DDisplayOps ops{G2D_DISPLAY_ABI_VERSION, sizeof(G2DDisplayOps), present, present_damage};
    G2DStatus           status = g2d_register_display(this, &ops);
    if (status == G2D_OK) display_installed_ = true;
    return status;
}

G2DStatus VmwareBackend::present(void *context, void *object, const G2DSurfaceDesc *desc)
{
    return present_damage(context, object, desc, nullptr);
}

G2DStatus VmwareBackend::present_damage(void *context, void *object, const G2DSurfaceDesc *desc,
                                        const G2DRect *requested_damage)
{
    auto &self = *static_cast<VmwareBackend *>(context);
    if (!self.healthy()) return G2D_DEVICE_LOST;
    if (!object || !desc) return G2D_INVALID;
    if (desc->width != self.display_width() || desc->height != self.display_height()) return G2D_UNSUPPORTED;
    const G2DRect full{0, 0, desc->width, desc->height};
    G2DRect       damage = requested_damage ? *requested_damage : full;
    if (damage.x < 0 || damage.y < 0 || !damage.width || !damage.height ||
        uint64_t(damage.x) + damage.width > desc->width || uint64_t(damage.y) + damage.height > desc->height)
        damage = full;

    // Keep both private scanouts at the same source version. The next alternating
    // buffer can therefore consume this frame's union without missing an older update.
    if (!self.scanout_valid_[0] || !self.scanout_valid_[1]) damage = full;
    for (uint32_t slot = 0; slot < 2; ++slot)
    {
        auto *&scanout = self.scanout_[slot];
        if (!scanout)
        {
            G2DSurfaceDesc packed = *desc;
            packed.format         = G2D_RGBA8888;
            packed.alpha_mode     = G2D_ALPHA_OPAQUE;
            packed.stride_bytes   = uint64_t(desc->width) * 4;
            G2DStatus status      = self.guest_.create(packed, &scanout, true);
            if (status != G2D_OK) return status;
        }
    }
    auto                    &source = *static_cast<SvgaGuestSurface *>(object);
    const G2DDriverOperation op{sizeof(G2DDriverOperation), G2D_OP_BLIT, G2D_COPY_RGBA, self.scanout_[0], &source,
                                damage, 0, 0, {}, 0};
    // Both scanouts have the same format and dimensions, so their opaque copy
    // uses identical constants. Upload once and retire both draws and unbinding
    // with one fence rather than seven synchronous protocol round trips.
    G2DStatus status = self.pixels_.constants(0, op, 0, 0, 0, 0, true);
    if (status == G2D_OK) status = self.pixels_.upload_constants();
    uint32_t  stream[128];
    uint32_t *words = stream;
    for (uint32_t slot = 0; slot < 2; ++slot)
        words = self.pixels_.draw(words, 0, *self.scanout_[slot], source, source, damage);
    // Clear every source binding in the same ordered stream. Completion still
    // proves the display owns its pixels before the core may evict the source.
    const uint32_t invalid = uint32_t(-1);
    const uint32_t unbind[]{1161, 8, invalid, invalid, 1149, 16, 0, 2, invalid,
                            invalid, 1148, 20, 0, 2, invalid, 0, 0};
    for (uint32_t word : unbind)
        *words++ = word;
    if (status == G2D_OK) status = self.transport_.execute_context(stream, uint32_t(words - stream), 1);
    if (status != G2D_OK)
    {
        self.scanout_valid_[0] = self.scanout_valid_[1] = false;
        return status;
    }

    auto *back = self.scanout_[self.scanout_slot_];
    status     = self.guest_.present(*back, &damage);
    if (status == G2D_OK)
    {
        self.scanout_valid_[0] = self.scanout_valid_[1] = true;
        self.scanout_slot_ ^= 1;
    }
    else
        self.scanout_valid_[0] = self.scanout_valid_[1] = false;
    return status;
}

G2DStatus VmwareBackend::quiesce(void *context)
{
    return static_cast<VmwareBackend *>(context)->stop();
}

G2DStatus VmwareBackend::stop()
{
    checked_ = display_installed_ = false;
    G2DStatus status              = guest_.stop();
    if (status == G2D_OK) status = transport_.stop();
    if (status != G2D_OK) return status;
    status = pixels_.reset();
    for (auto *&surface : scratch_)
    {
        if (status == G2D_OK) status = guest_.release(surface);
        if (status == G2D_OK) surface = nullptr;
    }
    for (auto *&surface : scanout_)
    {
        if (status == G2D_OK) status = guest_.release(surface);
        if (status == G2D_OK) surface = nullptr;
    }
    scanout_slot_ = 0;
    scanout_valid_[0] = scanout_valid_[1] = false;
    return status;
}
} // namespace gpu
