#pragma once

#include <efi/fbc.h>

/* Registers one GOP-backed DRM card and returns its card index. */
int drm_register_device(const FrameBufferConfig *gop);
