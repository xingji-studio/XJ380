#include <efi/boot.h>
#include <efi/fbc.h>
#include <graphics/display_mode.h>

#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(condition)) __builtin_abort();                                                                           \
    } while (0)

BOOT_CONFIG *EFI_BC = nullptr;
const FrameBufferConfig *fbc_addr = nullptr;

#define XJ_DISPLAY_MODE_NO_MODULE_EXPORTS
#include "../OpenXJ380/kernel/display_mode.cpp"
#undef XJ_DISPLAY_MODE_NO_MODULE_EXPORTS

int main()
{
    FrameBufferConfig framebuffer{nullptr, 1280, 1280, 768, kRGBR};
    fbc_addr = &framebuffer;

    CHECK(display_mode_count() == 1);
    XJDisplayMode current{};
    CHECK(display_mode_current(&current) == 0);
    CHECK(current.width == 1280 && current.height == 768);
    CHECK((current.flags & XJ_DISPLAY_MODE_CURRENT) != 0);

    BOOT_CONFIG boot{};
    boot.boot_flags = BOOT_FLAG_GOP_PROBE;
    boot.gop_probe.version = XJ_GOP_PROBE_VERSION;
    boot.gop_probe.captured_modes = 3;
    boot.gop_probe.modes[0] = {0, 0, 1280, 768, 1280, PixelRedGreenBlueReserved8BitPerColor, 0};
    boot.gop_probe.modes[1] = {0, 0, 1024, 768, 1024, PixelBlueGreenRedReserved8BitPerColor, 0};
    boot.gop_probe.modes[2] = {EFI_ERROR_MASK, 0, 800, 600, 800, PixelRedGreenBlueReserved8BitPerColor, 0};
    EFI_BC = &boot;

    CHECK(display_mode_count() == 2);
    XJDisplayMode mode{};
    CHECK(display_mode_get(1, &mode) == 0);
    CHECK(mode.mode_id == 1 && mode.width == 1024 && mode.height == 768);
    CHECK((mode.flags & XJ_DISPLAY_MODE_CURRENT) == 0);
    CHECK(display_mode_find(1, &mode) == 0 && mode.width == 1024);
    CHECK(display_mode_find(9, &mode) == -EINVAL);
    CHECK(display_mode_current(&current) == 0);
    CHECK(current.mode_id == 0 && (current.flags & XJ_DISPLAY_MODE_CURRENT) != 0);
    display_mode_set_runtime_available(1);
    CHECK(display_mode_get(1, &mode) == 0 && (mode.flags & XJ_DISPLAY_MODE_RUNTIME) != 0);
    CHECK(display_mode_set_current(1) == 0);
    CHECK(display_mode_current(&current) == 0 && current.mode_id == 1);
    display_mode_set_runtime_available(0);
    CHECK(display_mode_current(&current) == 0 && current.mode_id == 0);
    CHECK(display_mode_get(2, &mode) == -EINVAL);

    // VMware firmware can hand off a valid framebuffer while returning no
    // usable GOP mode records. Runtime backends must still expose a usable
    // catalog so the settings page does not render an empty card.
    boot.gop_probe.captured_modes = 0;
    display_mode_set_runtime_available(1);
    CHECK(display_mode_count() == 7);
    CHECK(display_mode_get(0, &mode) == 0 && mode.mode_id == 0 &&
          (mode.flags & XJ_DISPLAY_MODE_CURRENT) != 0);
    CHECK(display_mode_get(1, &mode) == 0 && mode.mode_id == 0x80000000U && mode.width == 800 &&
          mode.height == 600 && (mode.flags & XJ_DISPLAY_MODE_RUNTIME) != 0);
    CHECK(display_mode_set_current(mode.mode_id) == 0);
    CHECK(display_mode_current(&current) == 0 && current.mode_id == 0x80000000U);

    XJDisplayMode backend_catalog[3]{};
    backend_catalog[0].mode_id = 0x40000000U;
    backend_catalog[0].width = 1280;
    backend_catalog[0].height = 768;
    backend_catalog[0].stride = 1280;
    backend_catalog[0].pixel_format = kRGBR;
    backend_catalog[0].flags = XJ_DISPLAY_MODE_PREFERRED;
    backend_catalog[1].mode_id = 0x40000001U;
    backend_catalog[1].width = 1024;
    backend_catalog[1].height = 768;
    backend_catalog[1].stride = 1024;
    backend_catalog[1].pixel_format = kRGBR;
    backend_catalog[2].mode_id = 0x40000002U;
    backend_catalog[2].width = 0;
    backend_catalog[2].height = 768;
    display_mode_set_backend_catalog(backend_catalog, 3);
    CHECK(display_mode_count() == 2);
    CHECK(display_mode_get(0, &mode) == 0 && mode.mode_id == 0x40000000U);
    CHECK(mode.source == XJ_DISPLAY_MODE_SOURCE_BACKEND &&
          mode.validation == XJ_DISPLAY_MODE_VALIDATION_BACKEND);
    CHECK((mode.flags & (XJ_DISPLAY_MODE_RUNTIME | XJ_DISPLAY_MODE_VALIDATED | XJ_DISPLAY_MODE_CURRENT)) ==
          (XJ_DISPLAY_MODE_RUNTIME | XJ_DISPLAY_MODE_VALIDATED | XJ_DISPLAY_MODE_CURRENT));
    CHECK(display_mode_get(1, &mode) == 0 && mode.width == 1024 &&
          mode.source == XJ_DISPLAY_MODE_SOURCE_BACKEND &&
          (mode.flags & XJ_DISPLAY_MODE_CURRENT) == 0);
    CHECK(display_mode_set_current(0x40000001U) == 0);
    CHECK(display_mode_current(&current) == 0 && current.mode_id == 0x40000001U);
    display_mode_set_runtime_available(0);
    CHECK(display_mode_count() == 1);
    CHECK(display_mode_current(&current) == 0 && current.mode_id == 0);
    return 0;
}
