#pragma once

#include <efi/fbc.h>

// Only the permanent product graphics worker owns the managed compositor and
// display service. App-triggered forced refreshes keep the synchronous path.
bool graphics_gpu_is_worker();
void graphics_gpu_initialize(const FrameBufferConfig &framebuffer);
void graphics_gpu_service();
