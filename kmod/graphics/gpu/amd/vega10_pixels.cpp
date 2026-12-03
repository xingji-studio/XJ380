#include "kmod/graphics/gpu/nvidia/compute_pixels.h"

// This header's arithmetic is shared with the verified NVIDIA pixel program.
// The coordinate registers and entry ABI below are AMD GFX9.
using gpu::nvidia::device_pixel;
using gpu::nvidia::PixelDispatch;

extern "C" __attribute__((amdgpu_kernel)) void xj380_vega_pixels(const PixelDispatch *dispatch)
{
    const uint32_t x = __builtin_amdgcn_workgroup_id_x() * gpu::nvidia::kPixelThreadsX +
                       __builtin_amdgcn_workitem_id_x();
    const uint32_t y = __builtin_amdgcn_workgroup_id_y() * gpu::nvidia::kPixelThreadsY +
                       __builtin_amdgcn_workitem_id_y();
    if (x >= dispatch->width || y >= dispatch->height) return;

    auto *target = reinterpret_cast<uint32_t *>(dispatch->target + uint64_t(y) * dispatch->target_pitch);
    if (dispatch->operation == G2D_OP_FILL)
    {
        target[x] = dispatch->fill_color;
        return;
    }
    const auto *source = reinterpret_cast<const uint32_t *>(dispatch->source + uint64_t(y) * dispatch->source_pitch);
    const uint32_t pixel = source[x];
    if (dispatch->operation == G2D_OP_BLIT)
    {
        if (dispatch->mode == G2D_COPY_ALPHA_TEST && (pixel >> 24) <= dispatch->threshold) return;
        target[x] = device_pixel(pixel, 0, *dispatch);
        return;
    }
    target[x] = device_pixel(pixel, target[x], *dispatch);
}
