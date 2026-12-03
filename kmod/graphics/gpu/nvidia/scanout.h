#pragma once

#include <graphics/accel2d_display.h>

#include "copy_channel.h"

namespace gpu::nvidia {
struct Scanout
{
    G2DSurfaceView framebuffer;
    // On the display-owning GPU this is the GSP-reserved firmware console.
    // On a hybrid system the CE retires its readback before CPU aperture writes.
    CopyPages console;
};

struct ScanoutVerification
{
    BootResult result;
    bool console_mapping_mismatch{};
};

inline bool has_bar(const GpuPciBar &bar, uint64_t bytes)
{
    return bar.memory && bar.address && bar.bytes >= bytes && bar.bytes <= __UINT64_MAX__ - bar.address;
}

BootResult plan_console(const GpuPciDevice &device, uint64_t physical, uint64_t bytes, bool render,
                        CopyPages &pages, uint64_t &reservation);
BootResult check_scanout(CopyChannel &copy, const Scanout &output);
ScanoutVerification verify_scanout_pixels(CopyChannel &copy, const Scanout &output, CopyPixels source,
                                          const G2DRect *regions, uint32_t count);
G2DStatus present_scanout(CopyChannel &copy, const Scanout &output, CopyPixels source,
                          const G2DRect *regions, uint32_t count);
} // namespace gpu::nvidia
