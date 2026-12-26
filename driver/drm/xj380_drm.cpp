// Fixed-mode and GOP presentation code adapted from XJ380 code-cube, 4d272725.
#include <drm/xj380_drm.h>
#include <errno.h>
#if __STDC_HOSTED__
#include <stdio.h>
#include <string.h>
#else
#include <krlibc.h>
#include <proto.hpp>
#endif

namespace xj380_drm
{
bool fixed_mode(uint32_t width, uint32_t height, Mode &mode)
{
    if (!width || !height || width > max_dimension || height > max_dimension) return false;
    constexpr uint32_t preferred_driver = (1 << 3) | (1 << 6);
    constexpr uint32_t positive_sync = (1 << 0) | (1 << 2);
    mode = {};
    mode.hdisplay = width;
    mode.vdisplay = height;
    mode.vrefresh = 60;
    mode.type = preferred_driver;
    mode.flags = positive_sync;
    if (width == 1024 && height == 768)
    {
        mode.clock = 65000;
        mode.hsync_start = 1048;
        mode.hsync_end = 1184;
        mode.htotal = 1344;
        mode.vsync_start = 771;
        mode.vsync_end = 777;
        mode.vtotal = 806;
        mode.flags = (1 << 1) | (1 << 3); // Standard 1024x768 mode uses negative sync.
    }
    else if (width == 1920 && height == 1080)
    {
        mode.clock = 148500;
        mode.hsync_start = 2008;
        mode.hsync_end = 2052;
        mode.htotal = 2200;
        mode.vsync_start = 1084;
        mode.vsync_end = 1089;
        mode.vtotal = 1125;
    }
    else
    {
        // The firmware mode is already programmed. These timings describe
        // the fixed output to userspace; they are not hardware programming.
        mode.hsync_start = width + 32;
        mode.hsync_end = width + 80;
        mode.htotal = width + 160;
        mode.vsync_start = height + 3;
        mode.vsync_end = height + 9;
        mode.vtotal = height + 30;
        mode.clock = uint64_t(mode.htotal) * mode.vtotal * mode.vrefresh / 1000;
    }
    snprintf(mode.name, sizeof(mode.name), "%ux%u", width, height);
    return true;
}

bool dumb_layout(uint32_t width, uint32_t height, uint32_t bpp, Layout &layout, uint64_t &bytes)
{
    if (!width || !height || width > max_dimension || height > max_dimension || bpp != 32) return false;
    const uint32_t pitch = (width * 4 + 63) & ~uint32_t(63);
    constexpr uint64_t max_buffer_bytes = 64ULL * 1024 * 1024;
    if (uint64_t(pitch) * height > max_buffer_bytes) return false;
    layout = {width, height, pitch, 0, xrgb8888};
    bytes = uint64_t(pitch) * height;
    return true;
}

static bool rgb_memory(uint32_t format)
{
    return format == xbgr8888 || format == abgr8888;
}

bool valid_layout(const Layout &layout, uint64_t bytes)
{
    if (!layout.width || !layout.height || layout.width > max_dimension || layout.height > max_dimension ||
        (layout.pitch & 3) || (layout.offset & 3) || layout.pitch < uint64_t(layout.width) * 4 ||
        (!rgb_memory(layout.format) && layout.format != xrgb8888 && layout.format != argb8888)) return false;
    return uint64_t(layout.offset) + uint64_t(layout.height - 1) * layout.pitch + uint64_t(layout.width) * 4 <= bytes;
}

int present_gop(const FrameBufferConfig &target, uint64_t target_bytes, const Framebuffer &source)
{
    const Layout &layout = source.layout;
    if (!target.frame_buffer || !source.storage || target.horizontal_resolution != layout.width ||
        target.vertical_resolution != layout.height || target.pixels_per_scan_line < layout.width ||
        (target.pixel_format != kRGBR && target.pixel_format != kBGRR) ||
        !valid_layout(layout, source.bytes)) return -EINVAL;
    const uint64_t pitch = uint64_t(target.pixels_per_scan_line) * 4;
    const uint64_t row_bytes = uint64_t(layout.width) * 4;
    if (uint64_t(layout.height - 1) * pitch + row_bytes > target_bytes) return -EINVAL;

    // Code-cube's direct GOP copy. Keep the linear fast path when the byte
    // order matches, otherwise swap red/blue within each visible pixel.
    const bool copy = rgb_memory(layout.format) == (target.pixel_format == kRGBR);
    for (uint32_t y = 0; y < layout.height; ++y)
    {
        auto *dst = target.frame_buffer + uint64_t(y) * pitch;
        uint64_t offset = layout.offset + uint64_t(y) * layout.pitch;
        uint64_t remaining = row_bytes;
        while (remaining)
        {
            uint64_t span = remaining;
            const auto *src = source.resolve ? source.resolve(source.storage, offset, span) :
                                               static_cast<const uint8_t *>(source.storage) + offset;
            if (span > remaining) span = remaining;
            if (!src || !span || (span & 3)) return -EIO;
            if (copy) memcpy(dst, src, span);
            else
                for (uint64_t x = 0; x < span; x += 4)
                {
                    dst[x] = src[x + 2];
                    dst[x + 1] = src[x + 1];
                    dst[x + 2] = src[x];
                    dst[x + 3] = src[x + 3];
                }
            offset += span;
            remaining -= span;
            dst += span;
        }
    }
    return 0;
}

uint32_t OpenFile::drain(FlipEvent *out, uint32_t slots)
{
    if (!out) return 0;
    if (slots > count) slots = count;
    for (uint32_t i = 0; i < slots; ++i) out[i] = events[(head + i) % capacity];
    head = (head + slots) % capacity;
    count -= slots;
    return slots;
}

bool Card::initialize(uint32_t width, uint32_t height, const Backend &backend)
{
    if (backend_.present || !backend.acquire || !backend.release || !backend.present ||
        !fixed_mode(width, height, mode_)) return false;
    backend_ = backend;
    return true;
}

bool Card::claim_primary(OpenFile &file)
{
    if (!backend_.acquire || master_) return false;
    master_ = &file;
    return true;
}

int Card::set_master(OpenFile &file)
{
    if (!backend_.acquire) return -ENODEV;
    if (master_ && master_ != &file) return -EBUSY;
    if (output_owned_) return 0;
    if (const int error = backend_.acquire(backend_.context)) return error;
    master_ = &file;
    output_owned_ = true;
    return 0;
}

int Card::drop_master(OpenFile &file)
{
    if (master_ != &file) return -EACCES;
    current_ = 0;
    dpms_ = Dpms::On;
    master_ = nullptr;
    if (output_owned_)
    {
        output_owned_ = false;
        backend_.release(backend_.context);
    }
    return 0;
}

int Card::clear_framebuffer(OpenFile &file)
{
    if (master_ != &file) return -EACCES;
    current_ = 0;
    return 0;
}

int Card::set_dpms(OpenFile &file, Dpms state, const Framebuffer *frame)
{
    if (!is_master(file)) return -EACCES;
    if (state == dpms_) return 0;
    if (state == Dpms::On && current_)
    {
        if (!frame) return -ENOENT;
        return present(file, current_, *frame, false, 0);
    }
    if (state != Dpms::On && dpms_ == Dpms::On && output_owned_)
    {
        // The fixed GOP mode cannot power down the monitor. Publish black
        // without giving the native presenter back its lease or dropping the
        // current framebuffer. Repeat one zero block instead of allocating a frame.
        static constexpr uint8_t black[4096]{};
        const uint32_t pitch = uint32_t(mode_.hdisplay) * 4;
        const Framebuffer blank{black, uint64_t(pitch) * mode_.vdisplay,
                                {mode_.hdisplay, mode_.vdisplay, pitch, 0, xrgb8888},
                                [](const void *storage, uint64_t, uint64_t &span) {
                                    span = sizeof(black);
                                    return static_cast<const uint8_t *>(storage);
                                }};
        uint64_t completed_ns = 0;
        if (const int error = backend_.present(backend_.context, blank, completed_ns)) return error;
    }
    dpms_ = state;
    return 0;
}

void Card::close(OpenFile &file)
{
    if (master_ == &file) drop_master(file);
    file.head = file.count = 0;
}

int Card::present(OpenFile &file, uint32_t fb_id, const Framebuffer &frame, bool event, uint64_t user_data)
{
    if (master_ != &file) return -EACCES;
    if (!fb_id || !frame.storage || frame.layout.width != mode_.hdisplay || frame.layout.height != mode_.vdisplay ||
        !valid_layout(frame.layout, frame.bytes)) return -EINVAL;
    // Reserve room before touching output. Losing a completion silently can
    // leave a compositor waiting forever for a flip it already submitted.
    if (event && file.count == OpenFile::capacity) return -EBUSY;
    const bool deferred = !output_owned_;
    if (deferred)
    {
        if (const int error = set_master(file)) return error;
    }
    uint64_t completed_ns = 0;
    if (const int error = backend_.present(backend_.context, frame, completed_ns))
    {
        if (deferred)
        {
            output_owned_ = false;
            backend_.release(backend_.context);
        }
        return error;
    }
    current_ = fb_id;
    dpms_ = Dpms::On;
    ++sequence_;
    if (event)
    {
        constexpr uint32_t flip_complete = 2;
        file.events[(file.head + file.count) % OpenFile::capacity] =
            {flip_complete, sizeof(FlipEvent), user_data, uint32_t(completed_ns / 1000000000ULL),
             uint32_t((completed_ns % 1000000000ULL) / 1000ULL), sequence_, crtc_id};
        ++file.count;
    }
    return 0;
}
} // namespace xj380_drm
