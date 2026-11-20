#pragma once

#include <efi/fbc.h>
#include <stdint.h>

void     fbdev_setup(const FrameBufferConfig &fbc);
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
// Worker-owned display takeover. Target layout must match GOP; descriptors and
// pixel storage remain alive for the boot, including after replacement. Writers
// only copy RAM/mark damage; they never invoke a GPU or wait for its worker.
bool     fbdev_set_present_target(const FrameBufferConfig *target);
uint64_t fbdev_present_generation();
