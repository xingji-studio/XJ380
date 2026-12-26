#pragma once

#include <graphics/display_mode.h>

namespace gpu {
struct DisplayBounds
{
    uint32_t width, height;

    bool valid() const
    {
        return width && height && width <= 16384 && height <= 16384;
    }
};

// Only the recommendation is constrained by the visible area. Keep the full
// validated catalog intact for explicit choices and saved fixed resolutions.
inline uint32_t default_display_index(const XJDisplayMode *modes, uint32_t count, DisplayBounds bounds)
{
    uint32_t best = count, smallest = count;
    const auto pixels = [](const XJDisplayMode &mode) { return uint64_t(mode.width) * mode.height; };
    for (uint32_t i = 0; i < count; ++i)
    {
        const XJDisplayMode &mode = modes[i];
        constexpr uint32_t required = XJ_DISPLAY_MODE_RUNTIME | XJ_DISPLAY_MODE_VALIDATED;
        if ((mode.flags & required) != required || (mode.flags & (XJ_DISPLAY_MODE_PANNING | XJ_DISPLAY_MODE_BOOT_ONLY)))
            continue;
        if (smallest == count || pixels(mode) < pixels(modes[smallest])) smallest = i;
        if (mode.width > bounds.width || mode.height > bounds.height) continue;
        if (best != count)
        {
            const auto &selected = modes[best];
            if ((mode.flags ^ selected.flags) & XJ_DISPLAY_MODE_PREFERRED)
            {
                if (selected.flags & XJ_DISPLAY_MODE_PREFERRED) continue;
            }
            else if (pixels(mode) <= pixels(selected)) continue;
        }
        best = i;
    }
    // A very small host window may not fit even the smallest direct mode.
    return best == count ? smallest : best;
}
} // namespace gpu
