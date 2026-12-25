#pragma once

#include <stdint.h>

// Stable, pointer-free display mode records shared by the kernel and XAPI.
// Refresh timing is reserved until a backend can report connector timings.
#define XJ_DISPLAY_MODE_ABI_VERSION 1U
#define XJ_DISPLAY_MODE_MAX 64U

#define XJ_DISPLAY_MODE_CURRENT (1U << 0)
#define XJ_DISPLAY_MODE_BOOT_ONLY (1U << 1)
#define XJ_DISPLAY_MODE_RUNTIME (1U << 2)

struct XJDisplayMode
{
    uint32_t abi_version;
    uint32_t struct_size;
    uint32_t mode_id;
    uint32_t flags;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t pixel_format;
    uint32_t refresh_millihz;
    uint32_t reserved[3];
};

#ifdef __cplusplus
extern "C" {
#endif

uint32_t display_mode_count();
int      display_mode_get(uint32_t index, XJDisplayMode *mode);
int      display_mode_current(XJDisplayMode *mode);

#ifdef __cplusplus
}
#endif
