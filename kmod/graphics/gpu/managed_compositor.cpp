#include <graphics/accel2d_display.h>
#include <graphics/managed_compositor.h>
#include <graphics/pixel_compare.h>
#include <graphics/command_order.h>

extern "C" void *memcpy(void *, const void *, __SIZE_TYPE__);

namespace gpu {
namespace {
// Find a conservative all-opaque interior around the center of the clipped
// source. Borders/textures can retain arbitrary alpha. This is a CPU scan of
// the caller's immutable snapshot, never a read of a device surface.
G2DRect opaque_interior(const G2DSurfaceView &view, const G2DRect &rect)
{
    const auto *pixels = static_cast<const uint8_t *>(view.pixels);
    const auto  opaque = [&](int32_t x, int32_t y) {
        return pixels[uint64_t(y) * view.desc.stride_bytes + uint64_t(x) * 4 + 3] == 255;
    };
    const int32_t cx = rect.x + int32_t(rect.width / 2), cy = rect.y + int32_t(rect.height / 2);
    if (!opaque(cx, cy)) return {};
    int32_t left = cx, right = cx + 1, top = cy, bottom = cy + 1;
    while (left > rect.x && opaque(left - 1, cy))
        --left;
    while (right < int64_t(rect.x) + rect.width && opaque(right, cy))
        ++right;
    const auto opaque_row = [&](int32_t y) {
        for (int32_t x = left; x < right; ++x)
            if (!opaque(x, y)) return false;
        return true;
    };
    while (top > rect.y && opaque_row(top - 1))
        --top;
    while (bottom < int64_t(rect.y) + rect.height && opaque_row(bottom))
        ++bottom;
    const uint64_t area = uint64_t(right - left) * (bottom - top);
    // Small or highly fragmented rectangles do not justify extra fences.
    if (area < 4096 || area * 2 < uint64_t(rect.width) * rect.height) return {};
    return {left, top, uint32_t(right - left), uint32_t(bottom - top)};
}
} // namespace

G2DStatus ManagedCompositor::retire_completion(bool wait)
{
    if (!pending_) return G2D_OK;
    G2DStatus status = wait ? g2d_fence_wait(pending_, G2D_DEVICE_TIMEOUT_NS * 2) : g2d_fence_poll(pending_);
    if (g2d_fence_poll(pending_) == G2D_PENDING) return status;
    G2DFenceInfo info{};
    if (g2d_fence_info(pending_, &info) == G2D_OK)
    {
        stats_.gpu_commands += info.device_commands;
        stats_.cpu_commands += info.cpu_commands;
        graphics_perf_commands(pending_performance_, info.device_commands, info.cpu_commands);
    }
    graphics_perf_end(GFXPERF_RENDER_FENCE, pending_performance_, 0, status == G2D_OK);
    pending_performance_ = {};
    g2d_fence_release(pending_);
    pending_ = nullptr;
    return status;
}

void ManagedCompositor::discard()
{
    active_       = false;
    asynchronous_ = draining_ = false;
    count_                    = 0;
    for (auto &entry : sources_)
        entry.frame_key = nullptr;
}

void ManagedCompositor::clear_sources()
{
    for (auto &entry : sources_)
    {
        g2d_surface_release(entry.surface);
        entry = {};
    }
    source_bytes_ = 0;
}

G2DStatus ManagedCompositor::close()
{
    discard();
    G2DStatus status = retire_completion(false);
    if (pending_) return G2D_BUSY;
    clear_sources();
    g2d_surface_release(output_);
    output_ = nullptr;
    width_ = height_ = 0;
    return status;
}

G2DStatus ManagedCompositor::begin(uint32_t width, uint32_t height, bool native_copy_groups)
{
    // A second begin must not discard the continuation of an accepted frame.
    if (active_ && asynchronous_) return G2D_BUSY;
    discard();
    G2DStatus status = retire_completion(false);
    if (status != G2D_OK) return status;
    if (!width || !height || width > 8192 || height > 8192 || uint64_t(width) * height > 8U * 1024 * 1024)
        return G2D_UNSUPPORTED;
    if (!output_ || width_ != width || height_ != height)
    {
        G2DSurfaceDesc desc{width, height, uint64_t(width) * 4, G2D_RGBA8888, G2D_ALPHA_STRAIGHT};
        G2DSurface    *replacement = nullptr;
        status                     = g2d_surface_create(&desc, &replacement);
        if (status != G2D_OK) return status;
        g2d_surface_release(output_);
        output_ = replacement;
        width_  = width;
        height_ = height;
    }
    native_copy_groups_ = native_copy_groups;
    active_             = true;
    return G2D_OK;
}

G2DStatus ManagedCompositor::begin_async(uint32_t width, uint32_t height, bool native_copy_groups)
{
    G2DStatus status = begin(width, height, native_copy_groups);
    if (status == G2D_OK) asynchronous_ = true;
    return status;
}

G2DStatus ManagedCompositor::flush()
{
    G2DStatus status = retire_completion(!asynchronous_);
    if (status != G2D_OK || !count_) return status;
    // Borders and opaque interiors often occupy disjoint pixels. Preserve all
    // dependencies while avoiding a device-engine round trip for each strip.
    const uint64_t capabilities = g2d_driver_capabilities();
    if (native_copy_groups_ && (capabilities & G2D_CAP_COMPOSITE))
        group_independent_commands(commands_, count_);
    auto           native_type  = [&](const G2DCommand &command) {
        const uint64_t capability = command.type == G2D_OP_FILL   ? G2D_CAP_FILL
                                               : command.type == G2D_OP_BLIT ? G2D_CAP_BLIT
                                                                             : G2D_CAP_COMPOSITE;
        if (!(capabilities & capability)) return 0U;
        // Engine switches stay inside the native driver. A core submission
        // boundary checkpoints CPU pixels, which must happen only after the
        // complete device-capable frame. CPU capability boundaries still need
        // that checkpoint so software alpha sees preceding GPU writes.
        return 1U;
    };
    const uint32_t total = count_;
    for (uint32_t first = 0; first < total;)
    {
        uint32_t end = first + 1;
        while (end < total && native_type(commands_[end]) == native_type(commands_[first]))
            ++end;
        // Preserve the ordered CPU checkpoint at each capability boundary. A
        // BLT-only backend can batch fills/opaque copies around CPU alpha work,
        // rather than making an entire desktop frame CPU-only. Exact mode and
        // format admission still belongs to the core's per-operation query.
        const auto        fence_performance = graphics_perf_begin(GFXPERF_RENDER_FENCE);
        GraphicsPerfScope submit_performance(GFXPERF_SUBMIT);
        status = g2d_submit_frame(commands_ + first, end - first, nullptr, 0, &pending_);
        submit_performance.finish(status == G2D_OK);
        if (status != G2D_OK)
            graphics_perf_end(GFXPERF_RENDER_FENCE, fence_performance, 0, false);
        else
        {
            pending_performance_ = fence_performance;
            if (native_copy_groups_)
            {
                unsigned previous = 0;
                for (uint32_t i = first; i < end; ++i)
                {
                    const unsigned type = !native_type(commands_[i])                                   ? 0
                                          : commands_[i].type == G2D_OP_COMPOSITE || commands_[i].mode ? 2
                                                                                                       : 1;
                    if (type != previous)
                    {
                        if (type == 1)
                            ++stats_.copy_groups;
                        else if (type == 2)
                            ++stats_.blend_groups;
                    }
                    previous = type;
                }
            }
        }
        if (status != G2D_OK) return status;
        if (asynchronous_)
        {
            // The queue copied the accepted group. Keep the remaining groups
            // and all source identities until this fence retires; the caller
            // resumes the same operation without replaying an accepted prefix.
            for (uint32_t i = end; i < total; ++i)
                commands_[i - end] = commands_[i];
            count_    = total - end;
            draining_ = true;
            ++stats_.batches;
            return G2D_PENDING;
        }
        count_ = 0; // Accepted groups must never be resubmitted after an error.
        ++stats_.batches;
        status = retire_completion(true);
        if (status != G2D_OK) return status;
        first = end;
    }
    return G2D_OK;
}

G2DStatus ManagedCompositor::append(const G2DCommand &command)
{
    return append_group(&command, 1);
}

G2DStatus ManagedCompositor::append_group(const G2DCommand *commands, uint32_t count)
{
    if (!active_ || !commands || !count || count > G2D_MAX_COMMANDS) return G2D_INVALID;
    if (draining_ || count_ > G2D_MAX_COMMANDS - count)
    {
        const G2DStatus status = flush();
        if (status != G2D_OK) return status;
        draining_ = false;
    }
    for (uint32_t i = 0; i < count; ++i)
        commands_[count_++] = commands[i];
    return G2D_OK;
}

G2DStatus ManagedCompositor::fill(const G2DRect &rect, G2DColor color)
{
    return append({sizeof(G2DCommand), G2D_OP_FILL, 0, output_, nullptr, rect, 0, 0, color, 0});
}

G2DStatus ManagedCompositor::source(const G2DSurfaceView &view, Source **result)
{
    GraphicsPerfScope performance(GFXPERF_SOURCE);
    *result = nullptr;
    G2DSurfaceView checked{};
    G2DStatus      status = g2d_surface_wrap(&checked, &view.desc, view.pixels, view.bytes, G2D_ACCESS_READ);
    if (status != G2D_OK || !(view.access & G2D_ACCESS_READ)) return G2D_INVALID;
    if (view.desc.width > 8192 || view.desc.height > 8192 ||
        uint64_t(view.desc.width) * view.desc.height > 8U * 1024 * 1024)
        return G2D_UNSUPPORTED;
    // Cropped damage changes by a few pixels on every pointer report. Cache
    // bounded capacity classes rather than creating a new GPU allocation for
    // each exact crop size. The logical view is clipped before submission.
    uint32_t capacity_width  = (view.desc.width + 63U) & ~63U;
    uint32_t capacity_height = (view.desc.height + 63U) & ~63U;
    if (uint64_t(capacity_width) * capacity_height > 8U * 1024 * 1024)
    {
        capacity_width  = view.desc.width;
        capacity_height = view.desc.height;
    }
    auto same_layout = [&](const Source &entry) {
        return entry.desc.width == capacity_width && entry.desc.height == capacity_height &&
               entry.desc.format == view.desc.format && entry.desc.alpha_mode == view.desc.alpha_mode;
    };
    Source *slot = nullptr;
    for (auto &entry : sources_)
    {
        if (entry.frame_key == view.pixels && same_layout(entry) && entry.view_width == view.desc.width &&
            entry.view_height == view.desc.height)
        {
            *result = &entry;
            performance.finish();
            return G2D_OK;
        }
        if (!entry.frame_key && same_layout(entry) && entry.surface && (!slot || entry.previous_key == view.pixels))
            slot = &entry;
    }
    // Retain cached layouts for later frames. Choosing an occupied entry before
    // an empty one makes alternating damage sizes destroy/recreate a Surface
    // on every frame, and discards its persistent GPU allocation as well.
    if (!slot)
        for (auto &entry : sources_)
            if (!entry.frame_key && !entry.surface)
            {
                slot = &entry;
                break;
            }
    if (!slot)
        for (auto &entry : sources_)
            if (!entry.frame_key)
            {
                slot = &entry;
                break;
            }
    const uint64_t bytes = uint64_t(capacity_width) * capacity_height * 4;
    if (!slot || source_bytes_ - (slot ? slot->bytes : 0) + bytes > kSourceBytes)
    {
        // A large layer stack must not grow an unbounded set of CPU/GPU copies.
        // Drain the accepted work before retiring a pool entry referenced by it.
        status = flush();
        if (status != G2D_OK) return status;
        clear_sources();
        slot = &sources_[0];
    }
    if (!slot->surface || !same_layout(*slot))
    {
        G2DSurfaceDesc desc{capacity_width, capacity_height, uint64_t(capacity_width) * 4, view.desc.format,
                            view.desc.alpha_mode};
        G2DSurface    *replacement = nullptr;
        status                     = g2d_surface_create(&desc, &replacement);
        if (status != G2D_OK) return status;
        g2d_surface_release(slot->surface);
        source_bytes_ = source_bytes_ - slot->bytes + bytes;
        *slot         = {replacement, nullptr, nullptr, desc, bytes, 0, 0, false, false};
    }
    G2DSurfaceMap map{};
    status = g2d_cpu_begin(slot->surface, G2D_ACCESS_READ_WRITE, &map);
    if (status != G2D_OK) return status;
    bool     changed       = false;
    uint32_t first_changed = view.desc.height, last_changed = 0;
    uint64_t copied_bytes = 0;
    for (uint32_t y = 0; y < view.desc.height; ++y)
    {
        auto       *target = static_cast<uint8_t *>(map.view.pixels) + y * map.view.desc.stride_bytes;
        const auto *input  = static_cast<const uint8_t *>(view.pixels) + y * view.desc.stride_bytes;
        if (!equal_pixel_bytes(target, input, uint64_t(view.desc.width) * 4))
        {
            memcpy(target, input, uint64_t(view.desc.width) * 4);
            changed = true;
            if (first_changed > y) first_changed = y;
            last_changed  = y + 1;
            copied_bytes += uint64_t(view.desc.width) * 4;
        }
    }
    // Unchanged bytes with the same logical bounds retain the previous opacity
    // result. Capacity padding never participates in this decision.
    bool opaque = slot->opaque, transparent = slot->transparent;
    if (changed || slot->view_width != view.desc.width || slot->view_height != view.desc.height)
    {
        opaque      = true;
        transparent = true;
        for (uint32_t y = 0; y < view.desc.height && (opaque || transparent); ++y)
        {
            const auto        *input = static_cast<const uint8_t *>(view.pixels) + y * view.desc.stride_bytes;
            uint32_t           x     = 0;
            // RGBA and BGRA share the alpha byte. Classify two pixels at a
            // time without requiring aligned caller data or touching padding.
            constexpr uint64_t mask = 0xff000000ff000000ULL;
            for (; x + 1 < view.desc.width && (opaque || transparent); x += 2)
            {
                uint64_t pair;
                __builtin_memcpy(&pair, input + uint64_t(x) * 4, sizeof(pair));
                opaque      &= (pair & mask) == mask;
                transparent &= !(pair & mask);
            }
            if (x < view.desc.width && (opaque || transparent))
            {
                opaque      &= input[x * 4 + 3] == 255;
                transparent &= input[x * 4 + 3] == 0;
            }
        }
    }
    G2DRect dirty{0, changed ? int32_t(first_changed) : 0, changed ? view.desc.width : 0,
                  changed ? last_changed - first_changed : 0};
    status = g2d_cpu_end(&map, &dirty);
    if (status != G2D_OK) return status;
    slot->frame_key    = view.pixels;
    slot->previous_key = view.pixels;
    slot->view_width   = view.desc.width;
    slot->view_height  = view.desc.height;
    slot->opaque       = opaque;
    slot->transparent  = transparent;
    if (changed)
        ++stats_.uploads;
    else
        ++stats_.unchanged_sources;
    *result = slot;
    performance.finish(true, copied_bytes);
    return G2D_OK;
}

G2DStatus ManagedCompositor::composite(int32_t x, int32_t y, const G2DSurfaceView &view, const G2DRect &rect,
                                       uint32_t mode)
{
    if (!active_ || mode > G2D_BLEND_LEGACY_PEEK) return G2D_INVALID;
    if (draining_)
    {
        G2DStatus status = flush();
        if (status != G2D_OK) return status;
        draining_ = false;
    }
    Source   *input  = nullptr;
    G2DStatus status = source(view, &input);
    if (status != G2D_OK) return status;
    // Capacity padding is not part of the borrowed input. Normalize against
    // its logical bounds and the output in signed 64-bit arithmetic, matching
    // the CPU clipping contract even for negative/overlarge source rectangles.
    int64_t sx = rect.x, sy = rect.y, dx = x, dy = y, width = rect.width, height = rect.height;
    auto    clip_axis = [](int64_t &src, int64_t &dst, int64_t &length, uint32_t source_size, uint32_t output_size) {
        if (src < 0)
        {
            length += src;
            dst    -= src;
            src     = 0;
        }
        if (dst < 0)
        {
            length += dst;
            src    -= dst;
            dst     = 0;
        }
        if (length > int64_t(source_size) - src) length = int64_t(source_size) - src;
        if (length > int64_t(output_size) - dst) length = int64_t(output_size) - dst;
    };
    clip_axis(sx, dx, width, view.desc.width, width_);
    clip_axis(sy, dy, height, view.desc.height, height_);
    if (width <= 0 || height <= 0) return G2D_OK;
    // The ordinary sheet formula preserves every destination byte at alpha 0.
    // Peek has different legacy rounding even for zero alpha, so retain its
    // dispatch. Cache only a whole logical view, never capacity padding; source
    // bytes are compared again on the next frame before reusing this result.
    if (mode == G2D_BLEND_LEGACY_SHEET && view.desc.alpha_mode == G2D_ALPHA_STRAIGHT && input->transparent)
    {
        ++stats_.transparent_rectangles;
        stats_.transparent_pixels += uint64_t(width) * height;
        return G2D_OK;
    }
    // LEGACY_SHEET's alpha=255 branch is an exact RGBA copy, including alpha.
    // A rounded/glass border must not force the large opaque client interior
    // into a blend dispatch. All five regions are disjoint, and the source is
    // an independent managed snapshot, so this reordering preserves pixels.
    if (native_copy_groups_ && mode == G2D_BLEND_LEGACY_SHEET && !input->opaque)
    {
        const G2DRect whole{int32_t(sx), int32_t(sy), uint32_t(width), uint32_t(height)};
        const G2DRect core = opaque_interior(view, whole);
        if (core.width)
        {
            G2DCommand group[5]{};
            uint32_t   count = 0;
            const auto add   = [&](G2DRect rect, bool copy) {
                if (!rect.width || !rect.height) return;
                group[count++] = {sizeof(G2DCommand),
                                  copy ? G2D_OP_BLIT : G2D_OP_COMPOSITE,
                                  copy ? uint32_t(G2D_COPY_RGBA) : mode,
                                  output_,
                                  input->surface,
                                  rect,
                                  int32_t(dx + rect.x - sx),
                                  int32_t(dy + rect.y - sy),
                                  {},
                                  0};
            };
            const uint32_t top = uint32_t(core.y - whole.y), left = uint32_t(core.x - whole.x);
            add({whole.x, whole.y, whole.width, top}, false);
            add({whole.x, core.y + int32_t(core.height), whole.width, whole.height - top - core.height}, false);
            add({whole.x, core.y, left, core.height}, false);
            add({core.x + int32_t(core.width), core.y, whole.width - left - core.width, core.height}, false);
            add(core, true);
            const G2DStatus result = append_group(group, count);
            if (result == G2D_OK)
            {
                ++stats_.split_rectangles;
                stats_.split_copy_pixels  += uint64_t(core.width) * core.height;
                stats_.split_blend_pixels += uint64_t(whole.width) * whole.height - uint64_t(core.width) * core.height;
            }
            return result;
        }
    }
    const bool copy = mode == G2D_BLEND_LEGACY_SHEET && input->opaque;
    return append({
        sizeof(G2DCommand),
        copy ? G2D_OP_BLIT : G2D_OP_COMPOSITE,
        copy ? uint32_t(G2D_COPY_RGBA) : mode,
        output_,
        input->surface,
        {int32_t(sx), int32_t(sy), uint32_t(width), uint32_t(height)},
        int32_t(dx),
        int32_t(dy),
        {},
        0
    });
}

G2DStatus ManagedCompositor::finish(G2DSurfaceView &canvas, const G2DRect &damage)
{
    if (!active_) return G2D_INVALID;
    G2DStatus status = flush();
    if (status == G2D_PENDING) return status;
    if (status == G2D_OK)
    {
        GraphicsPerfScope performance(GFXPERF_CHECKPOINT);
        G2DSurfaceMap     map{};
        status = g2d_cpu_begin(output_, G2D_ACCESS_READ, &map);
        if (status == G2D_OK)
        {
            status = g2d_blit(&canvas, damage.x, damage.y, &map.view, &damage, G2D_COPY_RGBA, 0);
            g2d_cpu_end(&map, nullptr);
        }
        performance.finish(status == G2D_OK, status == G2D_OK ? uint64_t(damage.width) * damage.height * 4 : 0);
    }
    if (status == G2D_OK) ++stats_.frames;
    discard();
    return status;
}
} // namespace gpu
