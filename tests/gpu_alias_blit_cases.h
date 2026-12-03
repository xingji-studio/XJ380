#pragma once

#include <graphics/accel2d.h>

struct GpuAliasBlitCase
{
    G2DRect source;
    int32_t x, y;
    uint32_t mode, threshold;
};

inline constexpr uint32_t gpu_alias_width = 257, gpu_alias_height = 129;

inline constexpr GpuAliasBlitCase gpu_alias_blit_cases[] = {
    {{9, 11, 177, 85}, 10, 11, G2D_COPY_RGBA, 0},
    {{9, 11, 177, 85}, 8, 11, G2D_COPY_ALPHA_TEST, 97},
    {{9, 11, 177, 85}, 9, 12, G2D_COPY_RGB_ZERO_ALPHA, 0},
    {{9, 11, 177, 85}, 9, 10, G2D_COPY_RGB_OPAQUE, 0},
    {{20, 20, 192, 77}, 27, 23, G2D_COPY_RGBA, 0},
    {{20, 20, 192, 77}, 12, 25, G2D_COPY_ALPHA_TEST, 175},
    {{20, 20, 192, 77}, 26, 14, G2D_COPY_RGB_ZERO_ALPHA, 0},
    {{20, 20, 192, 77}, 11, 13, G2D_COPY_RGB_OPAQUE, 0},
    {{-4, 22, 76, 50}, 0, 24, G2D_COPY_ALPHA_TEST, 121},
    {{245, 9, 35, 90}, 237, 9, G2D_COPY_RGBA, 0},
    {{1, 4, 33, 87}, 185, 4, G2D_COPY_RGBA, 0},
    {{40, 36, 29, 26}, 40, 36, G2D_COPY_RGB_ZERO_ALPHA, 0},
};
