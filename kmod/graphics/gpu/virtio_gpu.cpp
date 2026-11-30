#include "virtio_gpu.h"
#include "display_patch.h"
#include <graphics/accel2d_driver3.h>
extern void write_serial_fmt(const char *, ...);

extern "C" void *malloc(__SIZE_TYPE__);
extern "C" void  free(void *);
extern "C" void *memcpy(void *, const void *, __SIZE_TYPE__);

namespace gpu {
namespace {
// Wire definitions follow the OASIS VirtIO 1.2 GPU protocol. See NOTICE and docs/GRAPHICS_GPU.md.
constexpr uint64_t kVirglFeature = 1ULL << 0;

struct Header
{
    uint32_t type, flags;
    uint64_t fence;
    uint32_t context, reserved;
};
struct Rect
{
    uint32_t x, y, width, height;
};
struct ResourceCommand
{
    Header   h;
    uint32_t id, padding;
};
struct Create2D
{
    Header   h;
    uint32_t id, format, width, height;
};
struct Create3D
{
    Header   h;
    uint32_t id, target, format, bind, width, height, depth, array_size, level, samples, flags, padding;
};
struct Attach
{
    Header   h;
    uint32_t id, entries;
    uint64_t address;
    uint32_t bytes, padding;
};
struct Transfer2D
{
    Header   h;
    Rect     rect;
    uint64_t offset;
    uint32_t id, padding;
};
struct Transfer3D
{
    Header   h;
    uint32_t x, y, z, width, height, depth;
    uint64_t offset;
    uint32_t id, level, stride, layer_stride;
};
struct Scanout
{
    Header   h;
    Rect     rect;
    uint32_t scanout, id;
};
struct Flush
{
    Header   h;
    Rect     rect;
    uint32_t id, padding;
};
struct DisplayInfo
{
    Header h;
    struct
    {
        Rect     rect;
        uint32_t enabled, flags;
    } outputs[16];
};
struct CapsetInfo
{
    Header   h;
    uint32_t id, version, bytes, padding;
};
struct ContextCreate
{
    Header   h;
    uint32_t length, flags;
    char     name[64];
};
struct Submit3D
{
    Header   h;
    uint32_t bytes, padding;
};
static_assert(sizeof(Header) == 24 && sizeof(Create3D) == 72 && sizeof(Transfer3D) == 72 && sizeof(Attach) == 48 &&
                  sizeof(DisplayInfo) == 408 && sizeof(ContextCreate) == 96,
              "VirtIO GPU wire layouts");

bool same_ticket(G2DDriverFence a, G2DDriverFence b)
{
    return a.sequence == b.sequence && a.device_generation == b.device_generation;
}

bool valid_rect(const VirtioResource &resource, const G2DRect &rect)
{
    return rect.x >= 0 && rect.y >= 0 && rect.width && rect.height && uint32_t(rect.x) < resource.desc.width &&
           uint32_t(rect.y) < resource.desc.height && rect.width <= resource.desc.width - uint32_t(rect.x) &&
           rect.height <= resource.desc.height - uint32_t(rect.y);
}

Transfer3D transfer_3d_request(const VirtioResource &resource, const G2DRect &rect, bool to_host, uint32_t context)
{
    const uint32_t stride = resource.desc.width * 4;
    return {{to_host ? 0x205U : 0x206U, 0, 0, context, 0}, uint32_t(rect.x), uint32_t(rect.y), 0,
            rect.width, rect.height, 1, uint64_t(rect.y) * stride + uint64_t(rect.x) * 4,
            resource.id, 0, stride, stride * resource.desc.height};
}

bool valid_upload_view(const VirtioResource *resource, const G2DSurfaceView &host)
{
    return resource && resource->backing.data && host.pixels && (host.access & G2D_ACCESS_READ) &&
           host.desc.width == resource->desc.width && host.desc.height == resource->desc.height && host.desc.height &&
           host.desc.format == resource->desc.format && host.desc.stride_bytes >= uint64_t(host.desc.width) * 4 &&
           host.desc.stride_bytes <= uint64_t(-1) / host.desc.height &&
           host.bytes >= host.desc.stride_bytes * (host.desc.height - 1) + uint64_t(host.desc.width) * 4;
}

void stage_upload(VirtioResource &resource, const G2DSurfaceView &host, const G2DRect &rect)
{
    auto *backing = static_cast<uint8_t *>(resource.backing.data);
    const auto *pixels = static_cast<const uint8_t *>(host.pixels);
    const uint64_t stride = uint64_t(host.desc.width) * 4;
    const uint64_t x_offset = uint64_t(rect.x) * 4;
    const uint64_t row_bytes = uint64_t(rect.width) * 4;
    for (uint32_t y = uint32_t(rect.y); y < uint32_t(rect.y) + rect.height; ++y)
        memcpy(backing + y * stride + x_offset, pixels + y * host.desc.stride_bytes + x_offset, row_bytes);
}
} // namespace

G2DStatus VirtioGpu::rpc(void *request, uint32_t bytes, uint32_t expected, void *response, uint32_t capacity)
{
    if (stopped_ || pending_token_ || bytes < sizeof(Header) || next_fence_ == uint64_t(-1)) return G2D_DEVICE_LOST;
    auto *header       = static_cast<Header *>(request);
    header->flags      = 1;
    header->fence      = ++next_fence_;
    uint64_t  fence    = header->fence;
    uint32_t  received = 0;
    // Only a primary GL scanout switch has both frequent use and a measured
    // short host reply. Leave resource work, flush and basic VirtIO unchanged.
    const bool short_reply = header->type == 0x103 && header->context == 0 && has_3d() && context_ == 2;
    G2DStatus status = transport_.exchange(request, bytes, response, capacity, &received,
                                           G2D_DEVICE_TIMEOUT_NS, short_reply);
    if (status == G2D_OK)
    {
        auto *reply = static_cast<const Header *>(response);
        if (received < capacity || reply->type != expected || !(reply->flags & 1) || reply->fence != fence)
            status = G2D_DEVICE_LOST;
    }
    if (status != G2D_OK)
    {
        write_serial_fmt("gpu virtio: command=%x context=%u fence=%llu status=%d bytes=%u\n", header->type,
                         header->context, fence, int(status), received);
        healthy_ = false;
        // This RPC can be one step of a resource or scanout transaction. Once
        // it poisons the device, callers must quiesce; BUSY would invite replay.
        if (status == G2D_BUSY) status = G2D_DEVICE_LOST;
    }
    return status;
}

G2DStatus VirtioGpu::command(void *request, uint32_t bytes)
{
    Header response{};
    return rpc(request, bytes, 0x1100, &response, sizeof(response));
}

G2DStatus VirtioGpu::start(const GpuPciDevice &pci, bool enable_3d)
{
    startup_display_query_timed_out_ = false;
    if (!stopped_ || resources_ || capset_) return G2D_BUSY;
    G2DStatus status = transport_.initialize(pci, 0, enable_3d ? kVirglFeature : 0);
    if (status != G2D_OK) return status;
    return finish_start();
}

G2DStatus VirtioGpu::restart(bool enable_3d)
{
    startup_display_query_timed_out_ = false;
    if (!stopped_ || capset_ || pending_token_) return G2D_BUSY;
    if (!transport_.reset_complete()) return G2D_DEVICE_LOST;
    for (auto *resource = resources_; resource; resource = resource->next)
        if (resource->exposed) return G2D_BUSY;
    // Failed creates can leave unpublished orphans after an ambiguous reset.
    // Reclaim only now, after acknowledgement and outside any release callback.
    while (resources_)
    {
        auto *orphan = resources_;
        resources_   = orphan->next;
        gpu_dma_release(&orphan->backing);
        free(orphan);
    }
    const G2DStatus status = transport_.restart(0, enable_3d ? kVirglFeature : 0);
    if (status != G2D_OK) return status;
    return finish_start();
}

G2DStatus VirtioGpu::finish_start()
{
    stopped_ = false;
    healthy_ = true;
    Header      request{0x100, 0, 0, 0, 0};
    DisplayInfo info{};
    G2DStatus   status = rpc(&request, sizeof(request), 0x1101, &info, sizeof(info));
    if (status != G2D_OK)
    {
        startup_display_query_timed_out_ = status == G2D_TIMED_OUT && (transport_.features() & kVirglFeature);
        return status;
    }
    status = transport_.config32(8, &scanouts_);
    if (status != G2D_OK || !scanouts_ || scanouts_ > 16)
    {
        healthy_ = false;
        return G2D_DEVICE_LOST;
    }
    if (info.outputs[0].enabled && info.outputs[0].rect.width && info.outputs[0].rect.height)
    {
        width_  = info.outputs[0].rect.width;
        height_ = info.outputs[0].rect.height;
    }
    // Reset already invalidates firmware resources. Claim the native display path before
    // issuing rendering commands so the emulated legacy VGA frontend cannot keep replacing
    // GL scanout/context state while the new renderer is being initialized. The caller must
    // have prepared display takeover/fallback before start(); automatic startup is gated on it.
    Scanout disabled{
        {0x103, 0, 0, 0, 0},
        {0, 0, 0, 0},
        0, 0
    };
    status = command(&disabled, sizeof(disabled));
    if (status != G2D_OK) return status;
    if (!(transport_.features() & kVirglFeature)) return G2D_OK; // Standard 2D supports display and transfers only.
    uint32_t capsets = 0;
    status           = transport_.config32(12, &capsets);
    if (status != G2D_OK || capsets > 64)
    {
        healthy_ = false;
        return G2D_DEVICE_LOST;
    }
    for (uint32_t i = 0; i < capsets; ++i)
    {
        ResourceCommand get_info{
            {0x108, 0, 0, 0, 0},
            i, 0
        };
        CapsetInfo caps{};
        status = rpc(&get_info, sizeof(get_info), 0x1102, &caps, sizeof(caps));
        if (status != G2D_OK) return status;
        if (caps.id != 1 || !caps.version || !caps.bytes || caps.bytes > 1024 * 1024 - sizeof(Header)) continue;
        capset_ = malloc(caps.bytes + sizeof(Header));
        if (!capset_) return G2D_NO_MEMORY;
        ResourceCommand get_caps{
            {0x109, 0, 0, 0, 0},
            1, 1
        };
        status = rpc(&get_caps, sizeof(get_caps), 0x1103, capset_, caps.bytes + sizeof(Header));
        if (status != G2D_OK) return status;
        capset_bytes_ = caps.bytes;
        // Keep only the protocol payload, independent of the temporary DMA response allocation.
        auto *payload = static_cast<uint8_t *>(capset_);
        for (uint32_t n = 0; n < caps.bytes; ++n)
            payload[n] = payload[n + sizeof(Header)];
        ContextCreate create{
            {0x200, 0,   0,   1,   0  },
            5, 0, {'X',   'J', '3', '8', '0'}
        };
        status = command(&create, sizeof(create));
        if (status == G2D_OK)
        {
            context_  = 1;
            contexts_ = 1;
        }
        return status;
    }
    return G2D_OK;
}

G2DStatus VirtioGpu::open_context(uint32_t id)
{
    if (!has_3d() || pending_token_) return G2D_DEVICE_LOST;
    if (id < 1 || id > 2) return G2D_INVALID;
    if (contexts_ & (1U << (id - 1))) return G2D_OK;
    ContextCreate create{
        {0x200, 0,   0,   id,  0  },
        5, 0, {'X',   'J', '3', '8', '0'}
    };
    G2DStatus status = command(&create, sizeof(create));
    if (status == G2D_OK) contexts_ |= 1U << (id - 1);
    return status;
}

G2DStatus VirtioGpu::select_context(uint32_t id)
{
    if (!healthy_ || stopped_ || pending_token_) return G2D_DEVICE_LOST;
    if (id < 1 || id > 2 || !(contexts_ & (1U << (id - 1)))) return G2D_INVALID;
    context_ = id;
    return G2D_OK;
}

G2DStatus VirtioGpu::attach_context(VirtioResource *resource)
{
    if (!has_3d() || pending_token_) return G2D_DEVICE_LOST;
    if (!resource || !resource->three_dimensional) return G2D_INVALID;
    uint32_t bit = 1U << (context_ - 1);
    if (resource->context_mask & bit) return G2D_OK;
    ResourceCommand attach{
        {0x202, 0, 0, context_, 0},
        resource->id, 0
    };
    G2DStatus status = command(&attach, sizeof(attach));
    if (status == G2D_OK) resource->context_mask |= bit;
    return status;
}

G2DStatus VirtioGpu::create(const G2DSurfaceDesc &desc, bool three_dimensional, uint32_t bind,
                            VirtioResource **resource)
{
    if (!resource) return G2D_INVALID;
    *resource = nullptr;
    if (!healthy_ || stopped_ || pending_token_) return G2D_DEVICE_LOST;
    if (!desc.width || !desc.height || desc.width > 16384 || desc.height > 16384 ||
        (desc.format != G2D_RGBA8888 && desc.format != G2D_BGRA8888) || (three_dimensional && !has_3d()))
        return G2D_UNSUPPORTED;
    if (next_resource_ == uint32_t(-1)) return G2D_DEVICE_LOST;
    auto *entry = static_cast<VirtioResource *>(malloc(sizeof(VirtioResource)));
    if (!entry) return G2D_NO_MEMORY;
    *entry                   = {};
    entry->desc              = desc;
    entry->id                = ++next_resource_;
    entry->three_dimensional = three_dimensional;
    entry->top_origin        = three_dimensional && (bind & (1U << 18));
    G2DStatus status         = gpu_dma_allocate(uint64_t(desc.width) * 4 * desc.height, &entry->backing);
    if (status != G2D_OK)
    {
        free(entry);
        return status;
    }
    // Track backing before any command can attach it. Failure/reset paths own and pin orphaned resources.
    entry->next     = resources_;
    resources_      = entry;
    uint32_t format = desc.format == G2D_BGRA8888 ? 1 : 67;
    if (three_dimensional)
    {
        Create3D create{
            {0x204, 0, 0, 0, 0},
            entry->id, 2, format, bind, desc.width, desc.height, 1, 1, 0, 0,
            entry->top_origin ? 1U : 0U, 0
        };
        status = command(&create, sizeof(create));
    }
    else
    {
        Create2D create{
            {0x101, 0, 0, 0, 0},
            entry->id, format, desc.width, desc.height
        };
        status = command(&create, sizeof(create));
    }
    if (status == G2D_OK)
    {
        Attach attach{
            {0x106, 0, 0, 0, 0},
            entry->id,
            1,
            entry->backing.physical,
            uint32_t(uint64_t(desc.width) * 4 * desc.height),
            0
        };
        status = command(&attach, sizeof(attach));
    }
    if (status == G2D_OK && three_dimensional) { status = attach_context(entry); }
    if (status != G2D_OK)
    {
        release(entry);
        return status;
    }
    entry->exposed = true;
    *resource      = entry;
    return G2D_OK;
}

void VirtioGpu::release(VirtioResource *resource)
{
    if (!resource) return;
    if (!stopped_)
    {
        if (healthy_ && !pending_token_)
        {
            for (uint32_t id = 1; id <= 2 && !stopped_; ++id)
            {
                uint32_t bit = 1U << (id - 1);
                if (!(resource->context_mask & bit)) continue;
                ResourceCommand detach{
                    {0x203, 0, 0, id, 0},
                    resource->id, 0
                };
                if (command(&detach, sizeof(detach)) != G2D_OK && stop() != G2D_OK) return;
                resource->context_mask &= ~bit;
            }
            ResourceCommand unref{
                {0x102, 0, 0, 0, 0},
                resource->id, 0
            };
            if (!stopped_ && command(&unref, sizeof(unref)) != G2D_OK && stop() != G2D_OK) return;
        }
        else if (stop() != G2D_OK)
            return;
    }
    VirtioResource **link = &resources_;
    while (*link && *link != resource)
        link = &(*link)->next;
    if (!*link) return;
    *link = resource->next;
    gpu_dma_release(&resource->backing);
    free(resource);
}

G2DStatus VirtioGpu::transfer(VirtioResource *resource, const G2DRect &rect, bool to_host)
{
    if (!resource || !valid_rect(*resource, rect) || !healthy_) return G2D_INVALID;
    if (resource->three_dimensional)
    {
        auto transfer = transfer_3d_request(*resource, rect, to_host, context_);
        return command(&transfer, sizeof(transfer));
    }
    if (!to_host) return G2D_UNSUPPORTED;
    const uint64_t offset = (uint64_t(rect.y) * resource->desc.width + uint32_t(rect.x)) * 4;
    Transfer2D transfer{
        {0x105, 0, 0, 0, 0},
        {uint32_t(rect.x), uint32_t(rect.y), rect.width, rect.height},
        offset, resource->id, 0
    };
    return command(&transfer, sizeof(transfer));
}

G2DStatus VirtioGpu::upload(VirtioResource *resource, const G2DSurfaceView &host, const DisplayPatch *patch)
{
    return upload_pixels(resource, host, {0, 0, host.desc.width, host.desc.height}, patch);
}

G2DStatus VirtioGpu::upload_region(VirtioResource *resource, const G2DSurfaceView &host, const G2DRect &rect)
{
    return upload_pixels(resource, host, rect, nullptr);
}

G2DStatus VirtioGpu::upload_regions(VirtioResource *resource, const G2DSurfaceView &host, const G2DRect *regions,
                                   uint32_t count)
{
    if (!healthy_ || stopped_ || pending_token_ || uint64_t(-1) - next_fence_ < count) return G2D_DEVICE_LOST;
    if (!valid_upload_view(resource, host) || !regions || !count || count > G2D_UPLOAD_MAX_REGIONS)
        return G2D_INVALID;
    if (count == 1) return upload_region(resource, host, regions[0]);
    if (!resource->three_dimensional) return G2D_UNSUPPORTED;
    for (uint32_t i = 0; i < count; ++i)
        if (!valid_rect(*resource, regions[i])) return G2D_INVALID;

    Transfer3D requests[G2D_UPLOAD_MAX_REGIONS];
    Header replies[G2D_UPLOAD_MAX_REGIONS];
    for (uint32_t i = 0; i < count; ++i)
    {
        stage_upload(*resource, host, regions[i]);
        requests[i] = transfer_3d_request(*resource, regions[i], true, context_);
        requests[i].h.flags = 1;
        requests[i].h.fence = ++next_fence_;
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    G2DStatus status = transport_.exchange_batch(requests, sizeof(requests[0]), replies, sizeof(replies[0]), count);
    if (status == G2D_OK)
        for (uint32_t i = 0; i < count; ++i)
            if (replies[i].type != 0x1100 || !(replies[i].flags & 1) || replies[i].fence != requests[i].h.fence)
                status = G2D_DEVICE_LOST;
    if (status == G2D_DEVICE_LOST || status == G2D_TIMED_OUT)
    {
        healthy_ = false;
        write_serial_fmt("gpu virtio: upload regions=%u context=%u status=%d\n", count, context_, int(status));
    }
    return status;
}

G2DStatus VirtioGpu::upload_pixels(VirtioResource *resource, const G2DSurfaceView &host, const G2DRect &rect,
                                   const DisplayPatch *patch)
{
    if (!healthy_ || stopped_ || pending_token_) return G2D_DEVICE_LOST;
    if (!valid_upload_view(resource, host) || !valid_rect(*resource, rect) ||
        (patch && !patch->fits(host.desc)))
        return G2D_INVALID;
    stage_upload(*resource, host, rect);
    if (patch)
    {
        auto *backing = static_cast<uint8_t *>(resource->backing.data);
        const uint64_t stride = uint64_t(host.desc.width) * 4;
        for (uint32_t y = uint32_t(patch->y); y < uint32_t(patch->y) + patch->source.desc.height; ++y)
            memcpy(backing + y * stride + uint64_t(patch->x) * 4, patch->row(y),
                   uint64_t(patch->source.desc.width) * 4);
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    return transfer(resource, rect, true);
}

G2DStatus VirtioGpu::download(VirtioResource *resource, const G2DRect &rect, G2DSurfaceView &host)
{
    if (!healthy_ || stopped_ || pending_token_) return G2D_DEVICE_LOST;
    if (!resource || !valid_rect(*resource, rect) || !host.pixels || !(host.access & G2D_ACCESS_WRITE) ||
        host.desc.width != rect.width || host.desc.height != rect.height || host.desc.format != resource->desc.format ||
        host.desc.stride_bytes != uint64_t(rect.width) * 4 || host.bytes < uint64_t(rect.width) * 4 * rect.height)
        return G2D_INVALID;
    G2DStatus status = transfer(resource, rect, false);
    if (status != G2D_OK) return status;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    for (uint32_t y = 0; y < rect.height; ++y)
        memcpy(static_cast<uint8_t *>(host.pixels) + uint64_t(y) * host.desc.stride_bytes,
               static_cast<const uint8_t *>(resource->backing.data) +
                   (uint64_t(uint32_t(rect.y) + y) * resource->desc.width + uint32_t(rect.x)) * 4,
               (__SIZE_TYPE__)rect.width * 4);
    return G2D_OK;
}

G2DStatus VirtioGpu::present(VirtioResource *resource, uint32_t scanout, VirtioScanoutTiming *timing)
{
    if (timing) *timing = {};
    if (!resource || scanout >= scanouts_ || !healthy_) return G2D_INVALID;
    Scanout set{
        {0x103, 0, 0, 0, 0},
        {0, 0, resource->desc.width, resource->desc.height},
        scanout, resource->id
    };
    const uint64_t before_set = timing ? gpu_now_ns() : 0;
    G2DStatus status = command(&set, sizeof(set));
    const uint64_t after_set = timing ? gpu_now_ns() : 0;
    if (timing && after_set >= before_set) timing->set_ns = after_set - before_set;
    if (status != G2D_OK) return status;
    Flush flush{
        {0x104, 0, 0, 0, 0},
        set.rect, resource->id, 0
    };
    status = command(&flush, sizeof(flush));
    if (timing)
    {
        const uint64_t after_flush = gpu_now_ns();
        if (after_flush >= after_set) timing->flush_ns = after_flush - after_set;
    }
    return status;
}

G2DStatus VirtioGpu::submit_3d(const uint32_t *words, uint32_t count, G2DDriverFence ticket)
{
    if (!has_3d() || pending_token_) return G2D_DEVICE_LOST;
    if (!words || !count || count > (16U * 1024 * 1024 - sizeof(Submit3D)) / 4 || !ticket.sequence ||
        !ticket.device_generation || next_fence_ == uint64_t(-1))
        return G2D_INVALID;
    uint32_t bytes  = sizeof(Submit3D) + count * 4;
    auto    *submit = static_cast<Submit3D *>(malloc(bytes));
    if (!submit) return G2D_NO_MEMORY;
    *submit = {
        {0x207, 1, ++next_fence_, context_, 0},
        count * 4, 0
    };
    memcpy(submit + 1, words, count * 4);
    uint64_t  token  = 0;
    G2DStatus status = transport_.submit(0, submit, bytes, sizeof(Header), &token);
    if (status == G2D_OK)
    {
        pending_ticket_ = ticket;
        pending_fence_  = submit->h.fence;
        pending_token_  = token;
        status          = G2D_PENDING;
    }
    free(submit);
    return status;
}

G2DStatus VirtioGpu::poll(G2DDriverFence ticket)
{
    if (!pending_token_ || !same_ticket(ticket, pending_ticket_)) return G2D_INVALID;
    Header    response{};
    uint32_t  bytes  = 0;
    G2DStatus status = transport_.collect(0, pending_token_, &response, sizeof(response), &bytes);
    if (status == G2D_PENDING) return status;
    if (status == G2D_OK && (bytes != sizeof(response) || response.type != 0x1100 || !(response.flags & 1) ||
                             response.fence != pending_fence_))
        status = G2D_DEVICE_LOST;
    if (status != G2D_OK)
        healthy_ = false;
    else
        pending_token_ = 0;
    return status;
}

G2DStatus VirtioGpu::execute_3d(const uint32_t *words, uint32_t count, uint64_t timeout_ns, VirtioDrawTiming *timing)
{
    if (timing) *timing = {};
    G2DDriverFence ticket{uint64_t(-1), next_fence_ + 1};
    G2DStatus      status = submit_3d(words, count, ticket);
    if (status != G2D_PENDING) return status;
    if (timing) timing->fence = pending_fence_;
    uint64_t started = gpu_now_ns();
    do
    {
        status = poll(ticket);
        if (status != G2D_PENDING) return status;
        const uint64_t before_sleep = gpu_now_ns();
        if (before_sleep - started >= timeout_ns)
        {
            healthy_ = false;
            return G2D_TIMED_OUT;
        }
        gpu_sleep_ns(100000ULL);
        if (timing)
        {
            const uint64_t after_sleep = gpu_now_ns();
            ++timing->sleeps;
            if (after_sleep >= before_sleep) timing->sleep_ns += after_sleep - before_sleep;
        }
    } while (true);
}

G2DStatus VirtioGpu::stop()
{
    healthy_         = false;
    G2DStatus status = transport_.stop();
    if (status != G2D_OK) return status;
    stopped_        = true;
    context_        = 0;
    contexts_       = 0;
    pending_token_  = 0;
    pending_fence_  = 0;
    pending_ticket_ = {};
    free(capset_);
    capset_       = nullptr;
    capset_bytes_ = 0;
    // CPU wrapper handles survive reset for release by their core/cache owner.
    // Do not reclaim even unpublished orphans here: stop may be nested inside
    // release(resource). Restart can reap those only after release has returned.
    return G2D_OK;
}

} // namespace gpu
