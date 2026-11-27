// SPDX-License-Identifier: Apache-2.0
#include <errno.h>
#include <graphics/accel2d_display.h>
#include <graphics/accel2d_image.h>
#include <graphics/retained_image.h>
#include <graphics/sheet.h>
#include <graphics/window/window.h>
#include <graphics/window_gpu.h>
#include <proto.hpp>

namespace {
struct Slot
{
    const SHEET   *sheet;
    uint64_t       generation;
    WindowGpuLayer layer;
};

// This registry extends the product compositor without changing SHEET or
// WINDOWLS layout. All slot accesses use the existing sheet metadata lock.
constexpr unsigned maximum_gpu_windows = 64;
Slot               slots[maximum_gpu_windows];

Slot *find_slot(const SHEET *sheet)
{
    if (!sheet) return nullptr;
    for (auto &slot : slots)
        if (slot.sheet == sheet) return &slot;
    return nullptr;
}

int image_error(G2DStatus status)
{
    if (status == G2D_NO_MEMORY) return -ENOMEM;
    if (status == G2D_BUSY || status == G2D_PENDING) return -EAGAIN;
    if (status == G2D_UNSUPPORTED) return -EOPNOTSUPP;
    return -EIO;
}

} // namespace

bool window_gpu_snapshot_locked(const SHEET *sheet, WindowGpuLayer *layer)
{
    if (!layer) return false;
    *layer     = {};
    Slot *slot = find_slot(sheet);
    if (!slot || slot->generation != sheet->buffer_generation) return false;
    *layer = slot->layer;
    gfx_retained_image_retain(layer->image);
    return true;
}

const WindowGpuLayer *window_gpu_layer_locked(const SHEET *sheet)
{
    Slot *slot = find_slot(sheet);
    return slot && slot->generation == sheet->buffer_generation ? &slot->layer : nullptr;
}

GfxRetainedImage *window_gpu_detach_locked(const SHEET *sheet)
{
    Slot *slot = find_slot(sheet);
    if (!slot) return nullptr;
    GfxRetainedImage *image = slot->layer.image;
    *slot                   = {};
    return image;
}

void window_gpu_release_layer(WindowGpuLayer *layer)
{
    if (!layer) return;
    gfx_retained_image_release(layer->image);
    *layer = {};
}

bool window_gpu_publish_paint_locked(SHEET *sheet, const WindowGpuLayer &layer, GfxRetainedImage **retired)
{
    if (!sheet || !layer.image || !layer.preserve_alpha || !retired) return false;
    *retired   = nullptr;
    Slot *slot = find_slot(sheet);
    if (!slot)
        for (auto &candidate : slots)
            if (!candidate.sheet)
            {
                slot = &candidate;
                break;
            }
    if (!slot) return false;
    gfx_retained_image_retain(layer.image);
    *retired = slot->layer.image;
    ++sheet->buffer_generation;
    *slot = {sheet, sheet->buffer_generation, layer};
    sheet_manager_note_mutation();
    return true;
}

void window_gpu_resize_locked(const SHEET *sheet, uint64_t old_generation, uint32_t width, uint32_t height, int32_t x,
                              int32_t y)
{
    Slot *slot = find_slot(sheet);
    if (!slot || slot->generation != old_generation) return;
    slot->generation = sheet->buffer_generation;
    if (slot->layer.source.width > width) slot->layer.source.width = width;
    if (slot->layer.source.height > height) slot->layer.source.height = height;
    slot->layer.x = x;
    slot->layer.y = y;
}

int window_gpu_materialize(WINDOWLS *window)
{
    WindowLifetimeGuard lifetime;
    if (!window || !window->w_sheet) return -EBADF;
    SHEET         *sheet = window->w_sheet;
    WindowGpuLayer layer{};
    lock_sheet_manager();
    bool retained = window_gpu_snapshot_locked(sheet, &layer);
    unlock_sheet_manager();
    if (!retained) return 0;

    G2DSurface   *surface = gfx_retained_image_surface(layer.image);
    G2DStatus     status  = g2d_readback_image(surface);
    G2DSurfaceMap map{};
    if (status == G2D_OK) status = g2d_cpu_wait_begin(surface, G2D_ACCESS_READ, &map, 1000000000ULL);
    if (status != G2D_OK)
    {
        window_gpu_release_layer(&layer);
        return image_error(status);
    }
    const size_t row_bytes = size_t(layer.source.width) * sizeof(SHEET_BUFFER);
    auto        *pixels    = static_cast<SHEET_BUFFER *>(malloc(row_bytes * layer.source.height));
    if (!pixels)
    {
        g2d_cpu_end(&map, nullptr);
        window_gpu_release_layer(&layer);
        return -ENOMEM;
    }
    // Convert outside the metadata lock, preserving native window alpha.
    for (uint32_t y = 0; y < layer.source.height; ++y)
    {
        const auto *source = static_cast<const uint8_t *>(map.view.pixels) +
                             uint64_t(layer.source.y + y) * map.view.desc.stride_bytes + uint64_t(layer.source.x) * 4;
        for (uint32_t x = 0; x < layer.source.width; ++x)
        {
            const unsigned red                         = map.view.desc.format == G2D_BGRA8888 ? 2 : 0;
            pixels[size_t(y) * layer.source.width + x] = {source[x * 4 + red], source[x * 4 + 1],
                                                          source[x * 4 + 2 - red],
                                                          layer.preserve_alpha ? source[x * 4 + 3] : uint8_t(255)};
        }
    }
    g2d_cpu_end(&map, nullptr);

    // The recursive window gate excludes scene capture, resize and app commits.
    // Keep each memcpy section bounded and restore IRQs between row groups.
    const uint32_t rows_per_chunk = row_bytes < 65536 ? uint32_t(65536 / row_bytes) : 1;
    for (uint32_t y = 0; y < layer.source.height;)
    {
        uint32_t end = y + rows_per_chunk;
        if (end > layer.source.height) end = layer.source.height;
        lock_sheet_manager();
        for (; y < end; ++y)
            memcpy(static_cast<SHEET_BUFFER *>(sheet->buffer) + size_t(layer.y + y) * sheet->width + layer.x,
                   pixels + size_t(y) * layer.source.width, row_bytes);
        unlock_sheet_manager();
    }
    lock_sheet_manager();
    GfxRetainedImage *retired = window_gpu_detach_locked(sheet);
    ++sheet->buffer_generation;
    sheet_manager_note_mutation();
    unlock_sheet_manager();
    gfx_retained_image_release(retired);
    free(pixels);
    window_gpu_release_layer(&layer);
    return 0;
}

int window_gpu_materialize_sheet(SHEET *sheet)
{
    WindowLifetimeGuard lifetime;
    lock_sheet_manager();
    const bool gpu = window_gpu_layer_locked(sheet) != nullptr;
    unlock_sheet_manager();
    if (!gpu) return 0;
    for (WINDOWLS *window = xwmii ? xwmii->start : nullptr; window; window = window->next)
        if (window->w_sheet == sheet) return window_gpu_materialize(window);
    return -EBADF;
}
