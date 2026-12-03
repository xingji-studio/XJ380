#pragma once

#include <graphics/accel2d.h>

namespace gpu::nvidia {
inline constexpr uint32_t kPixelThreadsX = 16, kPixelThreadsY = 8;

struct PixelDispatch
{
    uint64_t source, target;
    uint32_t source_pitch, target_pitch, width, height;
    uint32_t operation, mode, threshold, swap_red_blue;
    uint32_t fill_color, reserved;
};
static_assert(sizeof(PixelDispatch) == 56 && __builtin_offsetof(PixelDispatch, operation) == 32 &&
              __builtin_offsetof(PixelDispatch, fill_color) == 48);

#if defined(__CUDA_ARCH__)
#define XJ380_NV_PIXEL_INLINE __attribute__((device, always_inline)) inline
#else
#define XJ380_NV_PIXEL_INLINE inline
#endif

XJ380_NV_PIXEL_INLINE uint32_t swap_channels(uint32_t pixel)
{
    return (pixel & 0xff00ff00U) | ((pixel & 255) << 16) | ((pixel >> 16) & 255);
}

// Packed words take on the destination's byte order before any arithmetic.
// Keep the division order of the G2D reference for straight alpha and LCD coverage.
XJ380_NV_PIXEL_INLINE uint32_t device_pixel(uint32_t src, uint32_t dst, const PixelDispatch &args)
{
    if (args.operation == G2D_OP_FILL) return args.fill_color;
    if (args.swap_red_blue) src = swap_channels(src);
    const uint32_t src_alpha = src >> 24, dst_alpha = dst >> 24;
    if (args.operation == G2D_OP_BLIT)
    {
        if (args.mode == G2D_COPY_ALPHA_TEST && src_alpha <= args.threshold) return dst;
        if (args.mode == G2D_COPY_RGB_ZERO_ALPHA) return src & 0xffffffU;
        if (args.mode == G2D_COPY_RGB_OPAQUE) return src | 0xff000000U;
        return src;
    }

    if (args.mode == G2D_BLEND_SOURCE_OVER || args.mode == G2D_BLEND_LEGACY_COVERAGE)
    {
        const uint32_t coverage = args.mode == G2D_BLEND_LEGACY_COVERAGE ? src_alpha : 255U;
        const uint32_t alpha = (src_alpha * coverage + 127) / 255;
        if (!alpha) return dst;
        if (alpha == 255) return src;
        const uint32_t inverse = 255 - alpha;
        const uint32_t out_alpha = alpha + (dst_alpha * inverse + 127) / 255;
        uint32_t output = out_alpha << 24;
        for (uint32_t shift = 0; shift < 24; shift += 8)
        {
            const uint32_t fore = (src >> shift) & 255, back = (dst >> shift) & 255;
            const uint32_t color = (fore * alpha + back * dst_alpha * inverse / 255 + out_alpha / 2) / out_alpha;
            output |= (color & 255) << shift;
        }
        return output;
    }

    uint32_t out_alpha = dst_alpha;
    if (args.mode == G2D_BLEND_LEGACY_PEEK_RESOLVE)
    {
        if (dst_alpha != 1 && dst_alpha != 254) return dst;
        out_alpha ^= 1;
    }
    else if (args.mode != G2D_BLEND_LEGACY_PEEK)
    {
        if (!src_alpha) return dst;
        if (src_alpha == 255) return src;
        if (args.mode == G2D_BLEND_LEGACY_SHEET_MASK) out_alpha = dst_alpha >= 128 ? 254 : 1;
    }
    const uint32_t inverse = 255 - src_alpha;
    uint32_t output = out_alpha << 24;
    for (uint32_t shift = 0; shift < 24; shift += 8)
    {
        const uint32_t fore = (src >> shift) & 255, back = (dst >> shift) & 255;
        output |= ((fore * src_alpha + back * inverse) >> 8) << shift;
    }
    return output;
}
#undef XJ380_NV_PIXEL_INLINE
} // namespace gpu::nvidia
