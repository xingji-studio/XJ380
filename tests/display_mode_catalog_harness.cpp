#include <efi/boot.h>
#include <efi/fbc.h>
#include <graphics/display_mode.h>
#include "../kmod/graphics/vmware_viewport.h"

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

static void check_visible_default()
{
    const auto parse = [](const char *value) { return gpu::parse_vmware_viewport(value, __builtin_strlen(value)); };
    const auto viewport = parse("1 1718x918");
    CHECK(viewport.width == 1718 && viewport.height == 918);
    CHECK(gpu::parse_vmware_viewport("1 1280x768", sizeof("1 1280x768")).valid());
    CHECK(!parse("0 1718x918").valid());
    CHECK(!parse("1 0x768").valid());
    CHECK(!parse("1 640x").valid());
    CHECK(!parse("1 800x600x1").valid());
    CHECK(!parse("1 4294968096x600").valid());

    XJDisplayMode modes[10]{};
    uint32_t count = 0;
    const auto add = [&](uint32_t w, uint32_t h, uint32_t flags = 0) {
        auto &mode = modes[count++];
        mode.width = w;
        mode.height = h;
        mode.flags = XJ_DISPLAY_MODE_RUNTIME | XJ_DISPLAY_MODE_VALIDATED | flags;
    };
    add(3840, 2160, XJ_DISPLAY_MODE_PREFERRED);
    add(1920, 1080);
    add(1680, 1050); // Too tall for the viewport, even though its width fits.
    add(1600, 900);
    add(1280, 768, XJ_DISPLAY_MODE_CURRENT);
    add(640, 480);
    add(1700, 910, XJ_DISPLAY_MODE_PANNING);
    add(1920, 800); // Too wide, despite fitting the viewport's pixel budget.
    add(1718, 918, XJ_DISPLAY_MODE_BOOT_ONLY);
    CHECK(gpu::default_display_index(modes, count, viewport) == 3);
    CHECK(gpu::default_display_index(modes, count, {1280, 768}) == 4);
    CHECK(gpu::default_display_index(modes, count, {1920, 1080}) == 1);
    CHECK(gpu::default_display_index(modes, count, {3840, 2160}) == 0);
    CHECK(gpu::default_display_index(modes, count, {480, 320}) == 5);
    CHECK(gpu::default_display_index(modes + 6, 1, viewport) == 1);
    modes[4].flags |= XJ_DISPLAY_MODE_PREFERRED;
    CHECK(gpu::default_display_index(modes, count, viewport) == 4);
    CHECK((modes[0].flags & XJ_DISPLAY_MODE_RUNTIME) && modes[0].width == 3840);
}

int main()
{
    check_visible_default();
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
    auto &edid = boot.gop_probe.active.edids[0];
    const unsigned char edid_header[] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
    for (unsigned index = 0; index < sizeof(edid_header); ++index) edid.data[index] = edid_header[index];
    edid.data[18] = 1;
    edid.data[19] = 3;
    edid.data[54] = 0x02;
    edid.data[55] = 0x3a; // 148.50 MHz pixel clock.
    edid.data[56] = 0x80; // 1920 horizontal active pixels.
    edid.data[57] = 0x18;
    edid.data[58] = 0x71;
    edid.data[59] = 0x38; // 1080 vertical active lines.
    edid.data[60] = 0x2d;
    edid.data[61] = 0x40;
    unsigned edid_checksum = 0;
    for (unsigned index = 0; index < 127; ++index) edid_checksum += edid.data[index];
    edid.data[127] = static_cast<unsigned char>(-edid_checksum);
    edid.captured = 128;
    edid.bytes = 128;
    edid.selected_gop = 1;
    boot.gop_probe.active.captured = 1;
    EFI_BC = &boot;

    XJDisplayMode mode{};
    CHECK(display_mode_count() == 2);
    CHECK(display_mode_get_edid_mode_count() == 1);
    CHECK(display_mode_get_edid_mode(0, &mode) == 0 && mode.width == 1920 && mode.height == 1080 &&
          mode.source == XJ_DISPLAY_MODE_SOURCE_EDID && mode.validation == XJ_DISPLAY_MODE_VALIDATION_EDID);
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
