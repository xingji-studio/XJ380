#include <graphics/accel2d_damage.h>
#include <graphics/accel2d_device_frame.h>
#include <graphics/accel2d_display.h>
#include <graphics/accel2d_image.h>
#include <graphics/gpu_platform.h>
#include <graphics/rect_partition.h>
#include <graphics/window/paint_batch.h>
#include <krlibc.h>
#include <mm/alloc/alloc.h>
#include <proto.hpp>

struct PaintBatch
{
    G2DSurface *surface;
    G2DSurface *seed;
    G2DRect     seed_source;
    G2DRect     seed_destination;
    bool        resized_seed;
    bool        failed;
    G2DCommand  commands[G2D_MAX_COMMANDS];
    G2DCommand  resident_commands[G2D_MAX_COMMANDS];
    uint32_t    count;
    uint64_t    pixels;
    uint64_t    source_bytes;
    G2DRect     damage;
};

namespace {
// Small widget fills should not upload/read back a complete window just to
// change a few pixels. This only selects execution policy, never pixel output.
constexpr uint64_t minimum_device_pixels = 16384;
constexpr uint64_t maximum_surface_bytes = 64ULL * 1024 * 1024;
uint32_t           reported_device_batches;
uint32_t           reported_resident_batches;
uint32_t           reported_resident_failures;
uint32_t           reported_resized_seed;
constexpr uint32_t resized_seed_slots = 5; // Four strips and the retained overlap.

void report_resident_failure(G2DStatus status, bool submitted, bool seeded, uint32_t count)
{
    const uint32_t index = status < G2D_OK && status >= G2D_BAD_CONTEXT ? uint32_t(-status) : 0U;
    const uint32_t bit   = 1U << (index + (submitted ? 10U : 0U));
    if (!(__atomic_fetch_or(&reported_resident_failures, bit, __ATOMIC_RELAXED) & bit))
        write_serial_fmt("gpu paint: resident rejected step=%s status=%d commands=%u seed=%u\n",
                         submitted ? "completion" : "submit", int(status), count, uint32_t(seeded));
}

bool ensure_surface(PaintBatch *batch, const G2DSurfaceView &target)
{
    G2DSurfaceDesc desc{};
    if (g2d_surface_describe(batch->surface, &desc) != G2D_OK || desc.width != target.desc.width ||
        desc.height != target.desc.height || desc.format != target.desc.format ||
        desc.alpha_mode != target.desc.alpha_mode)
    {
        desc                    = target.desc;
        desc.stride_bytes       = uint64_t(desc.width) * 4;
        G2DSurface *replacement = nullptr;
        if (desc.stride_bytes * desc.height > maximum_surface_bytes ||
            g2d_surface_create(&desc, &replacement) != G2D_OK)
            return false;
        g2d_surface_release(batch->surface);
        batch->surface = replacement;
    }
    return true;
}

bool materialize_seed(PaintBatch *batch, const G2DSurfaceView &target)
{
    if (batch->failed) return false;
    if (!batch->seed) return true;
    if (!target.pixels || !g2d_damage_valid(batch->seed_destination, target.desc))
    {
        batch->failed = true;
        return false;
    }
    G2DStatus     status = g2d_readback_image(batch->seed);
    G2DSurfaceMap map{};
    if (status == G2D_OK) status = g2d_cpu_wait_begin(batch->seed, G2D_ACCESS_READ, &map, G2D_DEVICE_TIMEOUT_NS);
    if (status == G2D_OK)
    {
        const G2DRect &source = batch->seed_source, &destination = batch->seed_destination;
        for (uint32_t y = 0; y < destination.height; ++y)
        {
            memcpy(static_cast<uint8_t *>(target.pixels) + (uint64_t(destination.y) + y) * target.desc.stride_bytes +
                       uint32_t(destination.x) * 4,
                   static_cast<const uint8_t *>(map.view.pixels) + (uint64_t(source.y) + y) * map.view.desc.stride_bytes +
                       uint32_t(source.x) * 4,
                   size_t(source.width) * 4);
        }
        status = g2d_cpu_end(&map, nullptr);
    }
    if (status != G2D_OK)
    {
        batch->failed = true;
        return false;
    }
    g2d_surface_release(batch->seed);
    batch->seed = nullptr;
    batch->resized_seed = false;
    return true;
}

bool prepare_surface(PaintBatch *batch, const G2DSurfaceView &target)
{
    if (!ensure_surface(batch, target)) return false;
    G2DSurfaceMap map{};
    if (g2d_cpu_begin(batch->surface, G2D_ACCESS_WRITE, &map) != G2D_OK) return false;
    for (uint32_t y = 0; y < target.desc.height; ++y)
        memcpy(static_cast<uint8_t *>(map.view.pixels) + y * map.view.desc.stride_bytes,
               static_cast<const uint8_t *>(target.pixels) + y * target.desc.stride_bytes,
               size_t(target.desc.width) * 4);
    return g2d_cpu_end(&map, nullptr) == G2D_OK;
}

bool execute_device_batch(PaintBatch *batch, const G2DSurfaceView &target)
{
    if (batch->pixels < minimum_device_pixels || !g2d_driver_capabilities() || !prepare_surface(batch, target))
        return false;
    for (uint32_t i = 0; i < batch->count; ++i)
        batch->commands[i].dst = batch->surface;
    G2DFence *fence  = nullptr;
    G2DStatus status = g2d_submit_frame(batch->commands, batch->count, nullptr, 0, &fence);
    if (status != G2D_OK) return false;
    // A wait timeout is not completion. Keep the surface and fence pinned
    // through device quiesce/recovery before exposing or replaying any pixels.
    while ((status = g2d_fence_poll(fence)) == G2D_PENDING)
        g2d_fence_wait(fence, G2D_DEVICE_TIMEOUT_NS);
    G2DFenceInfo completion{};
    g2d_fence_info(fence, &completion);
    g2d_fence_release(fence);
    if (status != G2D_OK) return false;

    G2DSurfaceMap map{};
    if (g2d_cpu_begin(batch->surface, G2D_ACCESS_READ, &map) != G2D_OK) return false;
    // Copy the damage union once, even if all commands cover the same window.
    // Pixels between fills came from the unchanged checkpoint and remain exact.
    const G2DRect &rect = batch->damage;
    for (uint32_t y = 0; y < rect.height; ++y)
    {
        const uint64_t row = uint32_t(rect.y) + y;
        memcpy(static_cast<uint8_t *>(target.pixels) + row * target.desc.stride_bytes + uint32_t(rect.x) * 4,
               static_cast<const uint8_t *>(map.view.pixels) + row * map.view.desc.stride_bytes + uint32_t(rect.x) * 4,
               size_t(rect.width) * 4);
    }
    g2d_cpu_end(&map, nullptr);
    uint32_t kinds = 0, counts[3]{};
    for (uint32_t i = 0; i < batch->count; ++i)
    {
        const uint32_t index = batch->commands[i].type - G2D_OP_FILL;
        ++counts[index];
        kinds |= 1U << index;
    }
    const uint32_t report = 1U << kinds;
    if (completion.device_commands && !(__atomic_fetch_or(&reported_device_batches, report, __ATOMIC_RELAXED) & report))
        write_serial_fmt(
            "gpu paint: batch commands=%u fills=%u blits=%u composites=%u device_commands=%u cpu_commands=%u\n",
            completion.command_count, counts[0], counts[1], counts[2], completion.device_commands,
            completion.cpu_commands);
    return true;
}

bool prepare_batch(PaintBatch **batch, const G2DSurfaceView &target, uint32_t additional = 1)
{
    if (!*batch)
    {
        *batch = static_cast<PaintBatch *>(calloc(1, sizeof(PaintBatch)));
        if (!*batch) return false;
    }
    const uint32_t reserved = (*batch)->resized_seed ? resized_seed_slots : 1;
    if ((*batch)->count + additional + reserved > G2D_MAX_COMMANDS && !paint_batch_flush(*batch, target))
        return false;
    return !(*batch)->failed;
}

void record_damage(PaintBatch *batch, const G2DRect &rect)
{
    G2DRect &damage = batch->damage;
    if (batch->count == 1)
        damage = rect;
    else
    {
        const int32_t  left   = damage.x < rect.x ? damage.x : rect.x;
        const int32_t  top    = damage.y < rect.y ? damage.y : rect.y;
        const uint32_t right  = uint32_t(damage.x) + damage.width > uint32_t(rect.x) + rect.width
                                    ? uint32_t(damage.x) + damage.width
                                    : uint32_t(rect.x) + rect.width;
        const uint32_t bottom = uint32_t(damage.y) + damage.height > uint32_t(rect.y) + rect.height
                                    ? uint32_t(damage.y) + damage.height
                                    : uint32_t(rect.y) + rect.height;
        damage                = {left, top, right - uint32_t(left), bottom - uint32_t(top)};
    }
    batch->pixels += uint64_t(rect.width) * rect.height;
}

bool clip_image(const G2DSurfaceView &target, const G2DSurfaceView &source, G2DRect *rect, int32_t *x, int32_t *y)
{
    // Match synchronous G2D clipping using widened coordinates, including
    // signed origins and source rectangles extending beyond the source view.
    int64_t       left = 0, top = 0, right = rect->width, bottom = rect->height;
    const int64_t sx = rect->x, sy = rect->y, dx = *x, dy = *y;
    if (sx < 0) left = -sx;
    if (dx < 0 && -dx > left) left = -dx;
    if (sy < 0) top = -sy;
    if (dy < 0 && -dy > top) top = -dy;
    if (int64_t(source.desc.width) - sx < right) right = int64_t(source.desc.width) - sx;
    if (int64_t(target.desc.width) - dx < right) right = int64_t(target.desc.width) - dx;
    if (int64_t(source.desc.height) - sy < bottom) bottom = int64_t(source.desc.height) - sy;
    if (int64_t(target.desc.height) - dy < bottom) bottom = int64_t(target.desc.height) - dy;
    if (right <= left || bottom <= top) return false;
    *rect = {int32_t(sx + left), int32_t(sy + top), uint32_t(right - left), uint32_t(bottom - top)};
    *x    = int32_t(dx + left);
    *y    = int32_t(dy + top);
    return true;
}

bool clip_publication(G2DCommand *command, const G2DRect &publication)
{
    const bool    fill   = command->type == G2D_OP_FILL;
    const int64_t x      = fill ? command->rect.x : command->dst_x;
    const int64_t y      = fill ? command->rect.y : command->dst_y;
    const int64_t left   = x > publication.x ? x : publication.x;
    const int64_t top    = y > publication.y ? y : publication.y;
    const int64_t right  = x + command->rect.width < int64_t(publication.x) + publication.width
                               ? x + command->rect.width
                               : int64_t(publication.x) + publication.width;
    const int64_t bottom = y + command->rect.height < int64_t(publication.y) + publication.height
                               ? y + command->rect.height
                               : int64_t(publication.y) + publication.height;
    if (left >= right || top >= bottom) return false;
    if (fill)
        command->rect = {int32_t(left), int32_t(top), uint32_t(right - left), uint32_t(bottom - top)};
    else
    {
        // The recorder already owns a clipped, independent source snapshot.
        // Moving the destination edge must move that source edge by the same
        // amount, including for exact integer alpha-composite operations.
        command->rect.x      += int32_t(left - x);
        command->rect.y      += int32_t(top - y);
        command->rect.width   = uint32_t(right - left);
        command->rect.height  = uint32_t(bottom - top);
        command->dst_x        = int32_t(left);
        command->dst_y        = int32_t(top);
    }
    return true;
}
G2DSurface *snapshot_bitmap(const G2DSurfaceView &source, const G2DRect &rect)
{
    G2DSurfaceDesc desc{rect.width, rect.height, uint64_t(rect.width) * 4, source.desc.format, source.desc.alpha_mode};
    G2DSurface    *snapshot = nullptr;
    G2DSurfaceMap  map{};
    G2DStatus      status = g2d_surface_create(&desc, &snapshot);
    if (status == G2D_OK) status = g2d_cpu_begin(snapshot, G2D_ACCESS_WRITE, &map);
    if (status == G2D_OK)
    {
        status                = g2d_blit(&map.view, 0, 0, &source, &rect, G2D_COPY_RGBA, 0);
        const G2DStatus ended = g2d_cpu_end(&map, nullptr);
        if (status == G2D_OK) status = ended;
    }
    if (status == G2D_OK) return snapshot;
    g2d_surface_release(snapshot);
    return nullptr;
}

bool set_seed(PaintBatch **batch, G2DSurface *surface, const G2DRect &source, const G2DRect &destination, bool resized)
{
    G2DSurfaceDesc desc{};
    if (!batch || g2d_surface_describe(surface, &desc) != G2D_OK || !g2d_damage_valid(source, desc) ||
        desc.format != G2D_RGBA8888 || destination.x < 0 || destination.y < 0 ||
        destination.width != source.width || destination.height != source.height ||
        (resized && desc.alpha_mode != G2D_ALPHA_STRAIGHT))
        return false;
    if (!*batch) *batch = static_cast<PaintBatch *>(calloc(1, sizeof(PaintBatch)));
    if (!*batch || (*batch)->count || (*batch)->seed || (*batch)->failed) return false;
    g2d_surface_retain(surface);
    (*batch)->seed              = surface;
    (*batch)->seed_source       = source;
    (*batch)->seed_destination = destination;
    (*batch)->resized_seed      = resized;
    return true;
}
} // namespace

bool paint_batch_seed(PaintBatch **batch, G2DSurface *surface, const G2DRect &client)
{
    return set_seed(batch, surface, client, client, false);
}

bool paint_batch_seed_resized(PaintBatch **batch, G2DSurface *surface, const G2DRect &source,
                              const G2DRect &destination)
{
    return (g2d_driver_capabilities() & G2D_CAP_BLIT) && set_seed(batch, surface, source, destination, true);
}

G2DStatus paint_batch_complete_device(PaintBatch *batch, const G2DSurfaceView &target, G2DSurface **surface,
                                      const G2DRect *publication)
{
    if (!surface) return G2D_INVALID;
    *surface = nullptr;
    if (paint_batch_failed(batch)) return G2D_DEVICE_LOST;
    if (!batch || !batch->count || !g2d_driver_capabilities()) return G2D_UNSUPPORTED;
    const bool seeded = batch->seed != nullptr;
    // A small retained update must not download the old image merely to meet
    // the upload/checkpoint policy used for CPU-backed first frames.
    if (!seeded && (publication || batch->pixels < minimum_device_pixels)) return G2D_UNSUPPORTED;
    if (publication && (publication->x < 0 || publication->y < 0 || !publication->width || !publication->height ||
                        uint64_t(publication->x) + publication->width > target.desc.width ||
                        uint64_t(publication->y) + publication->height > target.desc.height))
        return G2D_INVALID;
    if (batch->resized_seed && (!target.pixels || !g2d_damage_valid(batch->seed_destination, target.desc) ||
                                batch->count > G2D_MAX_COMMANDS - resized_seed_slots))
        return G2D_INVALID;
    if (!(seeded ? ensure_surface(batch, target) : prepare_surface(batch, target))) return G2D_NO_MEMORY;
    uint32_t count = 0;
    G2DSurface *strip_surfaces[4]{};
    if (seeded)
    {
        const auto &destination = batch->seed_destination;
        const G2DRect full{0, 0, target.desc.width, target.desc.height};
        if (batch->resized_seed)
        {
            G2DRect strips[4]{};
            gpu::rectangle_strips(full, destination, strips);
            for (const auto &strip : strips)
            {
                if (!strip.width || !strip.height) continue;
                G2DSurface *snapshot = snapshot_bitmap(target, strip);
                if (!snapshot)
                {
                    for (auto *strip_surface : strip_surfaces) g2d_surface_release(strip_surface);
                    return G2D_NO_MEMORY;
                }
                strip_surfaces[count] = snapshot;
                batch->resident_commands[count++] = {sizeof(G2DCommand), G2D_OP_BLIT, G2D_COPY_RGBA,
                                                     batch->surface, snapshot, {0, 0, strip.width, strip.height},
                                                     strip.x, strip.y, {}, 0};
            }
        }
        batch->resident_commands[count++] = {
            sizeof(G2DCommand),
            G2D_OP_BLIT,
            G2D_COPY_RGBA,
            batch->surface,
            batch->seed,
            batch->resized_seed ? batch->seed_source : full,
            batch->resized_seed ? destination.x : 0,
            batch->resized_seed ? destination.y : 0,
            {},
            0
        };
    }
    const uint32_t base_commands = count;
    for (uint32_t i = 0; i < batch->count; ++i)
    {
        batch->resident_commands[count]       = batch->commands[i];
        batch->resident_commands[count].dst   = batch->surface;
        if (!publication || clip_publication(&batch->resident_commands[count], *publication)) ++count;
    }
    G2DFence      *fence = nullptr;
    const uint64_t started = gpu_now_ns();
    G2DStatus      status;
    for (;;)
    {
        status = g2d_submit_device_frame(batch->resident_commands, count, nullptr, 0, &fence);
        if (status != G2D_BUSY) break;
        // BUSY has accepted no work. A concurrent worker callback may own
        // admission briefly; retry outside every window/metadata lock instead
        // of turning a healthy resident frame into a readback checkpoint.
        const uint64_t elapsed = gpu_now_ns() - started;
        if (elapsed >= G2D_DEVICE_TIMEOUT_NS) break;
        const uint64_t remaining = G2D_DEVICE_TIMEOUT_NS - elapsed;
        gpu_sleep_ns(remaining < 1000000ULL ? remaining : 1000000ULL);
    }
    // A successful submission has retained all command surfaces through the fence.
    for (auto *strip_surface : strip_surfaces) g2d_surface_release(strip_surface);
    if (status != G2D_OK)
    {
        report_resident_failure(status, false, seeded, count);
        return status;
    }
    while ((status = g2d_fence_poll(fence)) == G2D_PENDING)
        g2d_fence_wait(fence, G2D_DEVICE_TIMEOUT_NS);
    G2DFenceInfo completion{};
    g2d_fence_info(fence, &completion);
    g2d_fence_release(fence);
    if (status != G2D_OK)
    {
        report_resident_failure(status, true, seeded, count);
        return status;
    }
    uint32_t kinds = 0, counts[3]{};
    for (uint32_t i = base_commands; i < count; ++i)
    {
        const uint32_t index = batch->resident_commands[i].type - G2D_OP_FILL;
        ++counts[index];
        kinds |= 1U << index;
    }
    // Report each operation combination with and without a retained seed once.
    // The seed copy contributes to completion.command_count, not app blits.
    const uint32_t report = 1U << (kinds + (seeded ? 8U : 0U) + (publication ? 16U : 0U));
    if (batch->resized_seed)
    {
        if (__atomic_fetch_add(&reported_resized_seed, 1U, __ATOMIC_RELAXED) < 8)
            write_serial_fmt("gpu paint: resident commands=%u seed=1 fills=%u blits=%u composites=%u "
                             "device_commands=%u cpu_commands=%u patch=%u seed_pixels=%llu reused=0 frame_copies=%u\n",
                             completion.command_count, counts[0], counts[1], counts[2], completion.device_commands,
                             completion.cpu_commands, uint32_t(publication != nullptr),
                             (unsigned long long)batch->seed_source.width * batch->seed_source.height,
                             base_commands - 1);
    }
    else if (!(__atomic_fetch_or(&reported_resident_batches, report, __ATOMIC_RELAXED) & report))
        write_serial_fmt("gpu paint: resident commands=%u seed=%u fills=%u blits=%u composites=%u "
                         "device_commands=%u cpu_commands=%u patch=%u\n",
                         completion.command_count, uint32_t(seeded), counts[0], counts[1], counts[2],
                         completion.device_commands, completion.cpu_commands, uint32_t(publication != nullptr));
    // The destination leaves the private recorder permanently. A subsequent
    // frame cannot overwrite an image retained by scene capture or scanout.
    *surface       = batch->surface;
    batch->surface = nullptr;
    paint_batch_discard(batch);
    return G2D_OK;
}

bool paint_batch_fills(PaintBatch **batch, const G2DSurfaceView &target, const G2DRect *rects,
                       uint32_t count, G2DColor color)
{
    if (!batch || !rects || !count || count >= G2D_MAX_COMMANDS || !(g2d_driver_capabilities() & G2D_CAP_FILL))
        return false;
    // The XAPI caller clips inclusive coordinates to the client first. Keep
    // the recorder strict and validate the whole primitive before queuing it.
    for (uint32_t i = 0; i < count; ++i)
    {
        const G2DRect &rect = rects[i];
        if (rect.x < 0 || rect.y < 0 || !rect.width || !rect.height ||
            uint64_t(rect.x) + rect.width > target.desc.width || uint64_t(rect.y) + rect.height > target.desc.height)
            return false;
    }
    if (!prepare_batch(batch, target, count)) return false;
    for (uint32_t i = 0; i < count; ++i)
    {
        G2DCommand &command = (*batch)->commands[(*batch)->count++];
        command             = {sizeof(G2DCommand), G2D_OP_FILL, 0, nullptr, nullptr, rects[i], 0, 0, color, 0};
        record_damage(*batch, rects[i]);
    }
    return true;
}

bool paint_batch_image(PaintBatch **batch, const G2DSurfaceView &target, int32_t x, int32_t y,
                       const G2DSurfaceView &source, const G2DRect &area, uint32_t type, uint32_t mode)
{
    if (!batch) return false;
    G2DSurfaceView destination = target;
    G2DOperation   operation{type, mode, &destination, &source, area, x, y, {}, 0};
    const uint64_t capability = type == G2D_OP_BLIT ? G2D_CAP_BLIT : type == G2D_OP_COMPOSITE ? G2D_CAP_COMPOSITE : 0;
    if (!capability || !(g2d_driver_capabilities() & capability) || g2d_query_cpu(&operation) != G2D_OK)
    {
        paint_batch_flush(*batch, target);
        return false;
    }
    G2DRect rect = area;
    if (!clip_image(target, source, &rect, &x, &y)) return true;
    // An aliased CPU source must observe preceding deferred writes first.
    const uintptr_t from = reinterpret_cast<uintptr_t>(source.pixels);
    const uintptr_t to   = reinterpret_cast<uintptr_t>(target.pixels);
    if (from < to + target.bytes && to < from + source.bytes && !paint_batch_flush(*batch, target)) return false;
    if (!prepare_batch(batch, target)) return false;
    const uint64_t bytes = uint64_t(rect.width) * rect.height * 4;
    if (bytes > maximum_surface_bytes)
    {
        paint_batch_flush(*batch, target);
        return false;
    }
    if ((*batch)->source_bytes + bytes > maximum_surface_bytes && !paint_batch_flush(*batch, target)) return false;
    G2DSurface *snapshot = snapshot_bitmap(source, rect);
    if (!snapshot)
    {
        paint_batch_flush(*batch, target);
        return false;
    }
    G2DCommand &command = (*batch)->commands[(*batch)->count++];
    command             = {
        sizeof(G2DCommand), type, mode, nullptr, snapshot, {0, 0, rect.width, rect.height},
             x, y, {},
             0
    };
    (*batch)->source_bytes += bytes;
    record_damage(*batch, {x, y, rect.width, rect.height});
    return true;
}

bool paint_batch_flush(PaintBatch *batch, const G2DSurfaceView &target)
{
    if (!batch) return true;
    if (!materialize_seed(batch, target)) return false;
    if (!batch->count) return !batch->failed;
    if (!execute_device_batch(batch, target))
    {
        G2DSurfaceView output = target;
        for (uint32_t i = 0; i < batch->count; ++i)
        {
            const G2DCommand &command = batch->commands[i];
            G2DSurfaceMap     source{};
            if (command.src && g2d_cpu_begin(command.src, G2D_ACCESS_READ, &source) != G2D_OK)
            {
                batch->failed = true;
                return false;
            }
            G2DOperation operation{
                command.type,           command.mode,  &output,       command.src ? &source.view : nullptr,
                command.rect,           command.dst_x, command.dst_y, command.color,
                command.alpha_threshold};
            const G2DStatus status = g2d_execute(&operation);
            if (command.src) g2d_cpu_end(&source, nullptr);
            if (status != G2D_OK)
            {
                batch->failed = true;
                return false;
            }
        }
    }
    paint_batch_discard(batch);
    return true;
}

bool paint_batch_failed(const PaintBatch *batch)
{
    return batch && batch->failed;
}

void paint_batch_discard(PaintBatch *batch)
{
    if (!batch) return;
    for (uint32_t i = 0; i < batch->count; ++i)
        g2d_surface_release(batch->commands[i].src);
    batch->count        = 0;
    batch->pixels       = 0;
    batch->source_bytes = 0;
    g2d_surface_release(batch->seed);
    batch->seed         = nullptr;
    batch->resized_seed = false;
    batch->failed      = false;
}

void paint_batch_destroy(PaintBatch *batch)
{
    if (!batch) return;
    paint_batch_discard(batch);
    g2d_surface_release(batch->surface);
    free(batch);
}
