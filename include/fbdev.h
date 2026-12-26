#pragma once

#include <efi/fbc.h>
#include <graphics/accel2d_damage.h>
#include <stdint.h>

void     fbdev_setup(const FrameBufferConfig &fbc, bool runtime_display = false);
// The display worker owns the compositor gate and waits for a gap in /dev/fb0
// operations. Existing mmap addresses remain valid across a layout change.
bool     fbdev_can_resize(uint32_t width, uint32_t height);
bool     fbdev_begin_resize();
void     fbdev_commit_resize(const FrameBufferConfig &target);
void     fbdev_end_resize();
bool     fbdev_ready();
uint8_t *fbdev_active_framebuffer();
uint8_t *fbdev_kernel_framebuffer();
void     fbdev_present_region(uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2);
void     fbdev_present_kernel_region(uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2);
struct FbdevDamageRect
{
    uint32_t x1, y1, x2, y2;
};

// Returns and clears the union of regions copied to the active presentation
// target since the previous call. A false result means the caller must update
// the full framebuffer conservatively.
bool fbdev_take_present_damage(FbdevDamageRect *damage);
struct FbdevPresentUpdate
{
    FbdevDamageRect damage;
    uint64_t generation;
    // A bounding union need not contain valid new pixels in its interior.
    bool exact, complete;
};
// The GPU-only display owner needs publication provenance as well as bounds.
// This consumes the same pending update as fbdev_take_present_damage.
bool fbdev_take_present_update(FbdevPresentUpdate *update);
struct FbdevPresentRegions
{
    uint64_t generation;
    G2DDamage damage;
};
// Consume the same update. An empty list with a generation means exact
// coverage is unavailable, such as after target replacement or overflow.
bool fbdev_take_present_regions(FbdevPresentRegions *update);
// Worker-owned display takeover. The target must match the active fbdev layout.
// Retire its storage only while holding both the fbdev and sheet flush gates.
// Writers only copy RAM and mark damage. They never wait for the GPU worker.
bool     fbdev_set_present_target(const FrameBufferConfig *target);
uint64_t fbdev_present_generation();
