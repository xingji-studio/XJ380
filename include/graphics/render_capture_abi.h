// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdint.h>

// Private XJ380 ioctl on renderD128. The input is an explicit PRIME FD, never
// a GPU resource number or address. Success returns a read-only, CLOEXEC image
// FD after a private GPU copy completes. The producer can then reuse its BO.
// The image is immutable and independent of the producer/context/PRIME FD.
// This is not a standard Linux DRM ioctl or an exportable coherent dma-buf.
#define GFX_RENDER_IMAGE_CAPTURE   0xc020647bU
#define GFX_RENDER_CAPTURE_VERSION 1U
#define GFX_RENDER_CAPTURE_Y_INVERTED 1U

struct GfxRenderCapture
{
    uint32_t version, flags;
    int32_t  prime_fd, image_fd;
    // Output only, derived from retained resource metadata. Format uses the
    // GFX_RENDER_IMAGE_* fourcc values; stride describes an optional readback.
    uint32_t width, height, stride, format;
};

#ifdef __cplusplus
static_assert(sizeof(GfxRenderCapture) == 32, "GPU capture ioctl layout");
#endif

// The image FD rejects read/write/mmap and PRIME import. A native window must
// opt into a consumer ABI that retains this image before closing the FD.
// CPU recovery explicitly materializes the image through its kernel consumer.
