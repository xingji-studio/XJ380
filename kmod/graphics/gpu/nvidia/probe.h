#pragma once

#include <efi/fbc.h>
#include <graphics/gpu_platform.h>

namespace gpu::nvidia {
class NvidiaCopyBackend;

struct ReadyDisplay
{
    GpuPciDevice pci;
    NvidiaCopyBackend *renderer;
};

bool start_nvidia(const FrameBufferConfig &framebuffer, uint64_t physical, bool render);
bool take_display(ReadyDisplay &display);
bool start_display_restart();
G2DStatus display_restart_status();
} // namespace gpu::nvidia
