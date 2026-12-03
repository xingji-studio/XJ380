#pragma once

#include <efi/fbc.h>
#include <graphics/gpu_platform.h>

namespace gpu::amd {
inline constexpr uint16_t kVendor = 0x1002;
enum class VegaMode
{
    Copy,
    Compute,
    Desktop
};
class VegaBackend;
bool      start_vega_probe(const FrameBufferConfig &framebuffer, uint64_t physical, VegaMode mode);
G2DStatus vega_display(GpuPciDevice &pci, VegaBackend *&renderer);
bool      start_vega_restart();
G2DStatus vega_restart_status();
} // namespace gpu::amd
