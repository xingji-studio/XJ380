#pragma once

#include <stdint.h>

#define XJ380_TASKBAR_ALPHA_KEY "taskbar_alpha"
#define XJ380_SHORTCUT_BAR_ALPHA_KEY "shortcut_bar_alpha"
#define XJ380_DOCK_ALPHA_DEFAULT 125
#define XJ380_DOCK_ALPHA_MAX 255

// Private graphics call from the Dock process to synchronize the taskbar's slot backgrounds.
#define SXAH_SET_TASKBAR_ALPHA 128956723895689216ULL

static inline uint8_t xj380_dock_alpha_from_number(double value)
{
    if (!(value >= 0 && value <= XJ380_DOCK_ALPHA_MAX)) return XJ380_DOCK_ALPHA_DEFAULT;
    uint8_t alpha = (uint8_t)value;
    return value == alpha ? alpha : XJ380_DOCK_ALPHA_DEFAULT;
}
