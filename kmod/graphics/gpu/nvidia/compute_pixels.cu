#include "compute_pixels.h"

using gpu::nvidia::PixelDispatch;
using gpu::nvidia::device_pixel;

extern "C" __attribute__((global)) void xj380_pixels(const PixelDispatch *dispatch)
{
    uint32_t bx, by, tx, ty;
    asm("mov.u32 %0, %%ctaid.x;\n\tmov.u32 %1, %%ctaid.y;\n\t"
        "mov.u32 %2, %%tid.x;\n\tmov.u32 %3, %%tid.y;"
        : "=r"(bx), "=r"(by), "=r"(tx), "=r"(ty));
    const uint32_t x = bx * gpu::nvidia::kPixelThreadsX + tx;
    const uint32_t y = by * gpu::nvidia::kPixelThreadsY + ty;
    if (x >= dispatch->width || y >= dispatch->height) return;

    auto *target = reinterpret_cast<uint32_t *>(dispatch->target + y * uint64_t(dispatch->target_pitch));
    if (dispatch->operation == G2D_OP_FILL)
    {
        target[x] = device_pixel(0, 0, *dispatch);
        return;
    }

    const auto *source = reinterpret_cast<const uint32_t *>(dispatch->source + y * uint64_t(dispatch->source_pitch));
    const uint32_t pixel = source[x];
    if (dispatch->operation == G2D_OP_BLIT)
    {
        if (dispatch->mode == G2D_COPY_ALPHA_TEST && (pixel >> 24) <= dispatch->threshold) return;
        target[x] = device_pixel(pixel, 0, *dispatch);
    }
    else
        target[x] = device_pixel(pixel, target[x], *dispatch);
}
