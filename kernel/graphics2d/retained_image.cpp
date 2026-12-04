// SPDX-License-Identifier: Apache-2.0
#include <graphics/retained_image.h>
#include <mm/alloc/alloc.h>
#include "internal.h"

struct GfxRetainedImage
{
    uint32_t    references;
    uint64_t    bytes;
    G2DSurface *surface;
};

namespace {
// The charge follows the immutable graphics image even after the originating
// window closes, until the compositor has retired all references.
constexpr uint64_t maximum_capture_bytes = 256ULL * 1024 * 1024;
constexpr uint32_t maximum_capture_count = 1024;
uint64_t capture_bytes;
uint32_t capture_count;

bool reserve_captured_image(GfxRetainedImage *image, uint64_t bytes)
{
    uint32_t count = __atomic_load_n(&capture_count, __ATOMIC_RELAXED);
    do
    {
        if (count >= maximum_capture_count) return false;
    } while (!__atomic_compare_exchange_n(&capture_count, &count, count + 1, false, __ATOMIC_ACQ_REL,
                                          __ATOMIC_RELAXED));
    uint64_t used = __atomic_load_n(&capture_bytes, __ATOMIC_RELAXED);
    do
    {
        if (!bytes || bytes > maximum_capture_bytes || used > maximum_capture_bytes - bytes)
        {
            __atomic_sub_fetch(&capture_count, 1U, __ATOMIC_RELEASE);
            return false;
        }
    } while (!__atomic_compare_exchange_n(&capture_bytes, &used, used + bytes, false, __ATOMIC_ACQ_REL,
                                          __ATOMIC_RELAXED));
    image->bytes = bytes;
    return true;
}
} // namespace

G2DStatus gfx_retained_image_from_surface(G2DSurface *surface, GfxRetainedImage **image)
{
    if (!image) return G2D_INVALID;
    *image = nullptr;
    G2DSurfaceDesc desc{};
    if (g2d_surface_describe(surface, &desc) != G2D_OK) return G2D_INVALID;
    auto *value = static_cast<GfxRetainedImage *>(calloc(1, sizeof(GfxRetainedImage)));
    if (!value) return G2D_NO_MEMORY;
    value->references = 1;
    if (!reserve_captured_image(value, desc.stride_bytes * desc.height))
    {
        gfx_retained_image_release(value);
        return G2D_NO_MEMORY;
    }
    g2d_surface_retain(surface);
    value->surface = surface;
    *image = value;
    return G2D_OK;
}

void gfx_retained_image_retain(GfxRetainedImage *image)
{
    if (image) __atomic_add_fetch(&image->references, 1U, __ATOMIC_RELAXED);
}

void gfx_retained_image_release(GfxRetainedImage *image)
{
    if (!image || __atomic_sub_fetch(&image->references, 1U, __ATOMIC_ACQ_REL)) return;
    g2d_surface_release(image->surface);
    if (image->bytes)
    {
        __atomic_sub_fetch(&capture_bytes, image->bytes, __ATOMIC_RELEASE);
        __atomic_sub_fetch(&capture_count, 1U, __ATOMIC_RELEASE);
    }
    free(image);
}

G2DSurface *gfx_retained_image_surface(const GfxRetainedImage *image)
{
    return image ? image->surface : nullptr;
}

bool gfx_retained_image_can_recycle(const GfxRetainedImage *image)
{
    return image && __atomic_load_n(&image->references, __ATOMIC_ACQUIRE) == 1 &&
           g2d_surface_can_recycle(image->surface);
}
