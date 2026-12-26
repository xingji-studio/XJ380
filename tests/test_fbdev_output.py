"""Execute production fbdev output routing with guarded RAM pages and GOP."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest
from ninja_compile import compile_with_ninja

ROOT = Path(__file__).resolve().parents[1]


class FbdevOutputTests(unittest.TestCase):
    def test_native_target_damage_pages_and_legacy_pixels(self):
        compiler = shutil.which('g++')
        if not compiler:
            self.skipTest('A host C++ compiler is required')
        source = (ROOT / 'driver/fbdev.cpp').read_text()
        body = 'namespace {\n' + source[source.index('constexpr uint32_t kFbPages'):source.index('static void fbdev_fill_fix')]
        body += '\n}\n'
        body += source[source.index('bool fbdev_ready()'):]
        harness = r'''
#include <fbdev.h>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <drm/xj380_drm.h>
#include <optional>
#include <vector>
using std::memcpy;
#define MIN(a, b) ((a) < (b) ? (a) : (b))
static std::vector<std::array<int, 4>> damages;
struct spin_t { bool held{}; };
static void spin_lock(spin_t *lock) { assert(!lock->held); lock->held = true; }
static void spin_unlock(spin_t *lock) { assert(lock->held); lock->held = false; }
static bool preemptible = true;
static bool scheduler_is_enabled() { return preemptible; }
static bool are_interrupts_enabled() { return true; }
static uint64_t nanoTime();
static void scheduler_sleep_ns(uint64_t ns);
static void serial_redraw_screen_overlay_part(int x1, int y1, int x2, int y2)
{
    assert(x1 < x2 && y1 < y2);
    damages.push_back({x1, y1, x2, y2});
}
''' + body + r'''
static uint64_t now_ns;
static void (*on_sleep)();
static unsigned sleeps;
static std::optional<FbdevNativeAccess> first_writer, second_writer;

static uint64_t nanoTime() { return now_ns; }
static void scheduler_sleep_ns(uint64_t ns)
{
    assert(!g_fbdev.damage_lock.held && ns);
    ++sleeps;
    now_ns += ns;
    if (on_sleep) on_sleep();
}

int main()
{
    constexpr unsigned width = 19, height = 11, pitch = 24 * 4, bytes = height * pitch;
    std::array<uint8_t, bytes> gop{}, mirror{}, expected{};
    std::array<uint8_t, bytes * 2> backing{};
    gop.fill(0x71); mirror.fill(0x71); expected.fill(0x71);
    for (unsigned i = 0; i < backing.size(); ++i) backing[i] = uint8_t(i * 31 + i / 5);
    FrameBufferConfig firmware{gop.data(), 24, width, height, PixelFormat::kBGRR};
    FrameBufferConfig native{mirror.data(), 24, width, height, PixelFormat::kBGRR};
    assert(!fbdev_set_present_target(&native) && !fbdev_present_generation());
    g_fbdev.fbc = &firmware;
    g_fbdev.present_target = &firmware;
    g_fbdev.target_epoch = 1;
    g_fbdev.buffer = backing.data();
    g_fbdev.bytes_per_page = bytes;
    g_fbdev.total_bytes = bytes * 2;
    g_fbdev.ready = true;
    auto expect = [&](unsigned page, unsigned x1, unsigned y1, unsigned x2, unsigned y2) {
        for (unsigned y = y1; y < y2; ++y)
            for (unsigned x = x1; x < x2; ++x)
                for (unsigned channel = 0; channel < 4; ++channel)
                    expected[y * pitch + x * 4 + channel] = backing[page * bytes + y * pitch + x * 4 + channel];
    };
    assert(fbdev_present_kernel_region_observed(2, 1, 7, 5) == 1);
    expect(0, 2, 1, 7, 5);
    assert(gop == expected && mirror != expected && fbdev_present_generation() == 1);
    FbdevDamageRect damage{};
    assert(!fbdev_take_present_damage(nullptr));
    assert(fbdev_take_present_damage(&damage));
    assert(damage.x1 == 2 && damage.y1 == 1 && damage.x2 == 7 && damage.y2 == 5);
    assert(!fbdev_take_present_damage(&damage));
    const auto old_gop = gop;
    assert(fbdev_set_present_target(&native));
    assert(fbdev_direct_presentation_epoch() == 0);
    auto bad = native; bad.pixels_per_scan_line++;
    assert(!fbdev_set_present_target(&bad) && !fbdev_set_present_target(nullptr));
    g_fbdev.active_page = 1;
    fbdev_present_region(0, 0, ~0U, ~0U);
    expect(1, 0, 0, width, height);
    assert(mirror == expected && gop == old_gop);
    assert(fbdev_take_present_damage(&damage));
    assert(damage.x1 == 0 && damage.y1 == 0 && damage.x2 == width && damage.y2 == height);
    // Kernel damage still comes from page zero while a fullscreen page is active.
    assert(fbdev_present_kernel_region_observed(4, 3, 16, 9) == 0);
    expect(0, 4, 3, 16, 9);
    assert(mirror == expected && gop == old_gop);
    assert(fbdev_take_present_damage(&damage));
    assert(damage.x1 == 4 && damage.y1 == 3 && damage.x2 == 16 && damage.y2 == 9);
    // Separate old/new pointer regions must remain one union until consumed.
    fbdev_present_kernel_region(1, 1, 4, 3);
    fbdev_present_kernel_region(11, 6, 17, 10);
    expect(0, 1, 1, 4, 3);
    expect(0, 11, 6, 17, 10);
    assert(mirror == expected && fbdev_take_present_damage(&damage));
    assert(damage.x1 == 1 && damage.y1 == 1 && damage.x2 == 17 && damage.y2 == 10);
    assert(!fbdev_take_present_damage(&damage));
    // Subpixel byte damage rounds to complete pixels, clips hidden pitch bytes
    // and correctly spans multiple rows, including the first/last partial row.
    const size_t begin = 2 * pitch + 5, length = 4 * pitch + 81;
    fbdev_present_page_byte_range(1, begin, length);
    const size_t end = begin + length;
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x)
            if (y * pitch + x * 4 < end && y * pitch + x * 4 + 4 > begin)
                for (unsigned c = 0; c < 4; ++c)
                    expected[y * pitch + x * 4 + c] = backing[bytes + y * pitch + x * 4 + c];
    assert(mirror == expected && gop == old_gop);
    const auto generation = fbdev_present_generation();
    fbdev_present_region(19, 0, 20, 4);
    fbdev_present_page_byte_range(1, bytes, 100);
    fbdev_present_page_byte_range(2, 0, bytes);
    assert(fbdev_present_generation() == generation && mirror == expected);
    fbdev_copy_page_to_gop(0);
    expect(0, 0, 0, width, height);
    assert(mirror == expected && gop == old_gop && fbdev_active_framebuffer() == backing.data() + bytes);
    assert(fbdev_set_present_target(&firmware));
    assert(fbdev_direct_presentation_epoch() == 3);
    fbdev_present_region(0, 0, width, height);
    expect(1, 0, 0, width, height);
    assert(gop == expected);
    fbdev_take_present_damage(&damage);
    fbdev_present_kernel_region(0, 0, 2, 2);
    fbdev_present_kernel_region(width - 2, height - 2, width, height);
    FbdevPresentUpdate update{};
    assert(!fbdev_take_present_update(nullptr) && fbdev_take_present_update(&update));
    assert(!update.exact && !update.complete && update.damage.x1 == 0 && update.damage.y1 == 0 &&
           update.damage.x2 == width && update.damage.y2 == height &&
           update.generation == fbdev_present_generation());
    assert(!fbdev_take_present_update(&update));
    fbdev_present_kernel_region(0, 0, width, height);
    fbdev_present_kernel_region(2, 2, 4, 4);
    assert(fbdev_take_present_update(&update) && update.complete);
    fbdev_present_kernel_region(2, 2, 4, 4);
    assert(fbdev_take_present_update(&update) && update.exact && !update.complete);
    assert(fbdev_set_present_target(&native));
    assert(fbdev_take_present_update(&update) && !update.exact && !update.complete);
    FbdevPresentRegions regions{};
    fbdev_present_kernel_region(0, 0, 2, 2);
    fbdev_present_kernel_region(width - 2, height - 2, width, height);
    assert(!fbdev_take_present_regions(nullptr) && fbdev_take_present_regions(&regions));
    assert(regions.generation == fbdev_present_generation() && regions.damage.count == 2);
    assert(regions.damage.regions[0].x == 0 && regions.damage.regions[0].width == 2);
    assert(regions.damage.regions[1].x == int32_t(width - 2) && regions.damage.regions[1].height == 2);
    assert(!fbdev_take_present_update(&update));
    fbdev_present_kernel_region(2, 2, 4, 4);
    fbdev_present_kernel_region(4, 2, 6, 4);
    assert(fbdev_take_present_regions(&regions) && regions.damage.count == 1);
    assert(regions.damage.regions[0].x == 2 && regions.damage.regions[0].width == 4);
    for (unsigned i = 0; i <= G2D_DISPLAY_MAX_REGIONS; ++i)
        fbdev_present_kernel_region(i * 2, 2, i * 2 + 1, 3);
    assert(fbdev_take_present_regions(&regions) && regions.damage.count == 0);
    for (unsigned i = 0; i <= G2D_DISPLAY_MAX_REGIONS; ++i)
        fbdev_present_kernel_region(i * 2, 2, i * 2 + 1, 3);
    fbdev_present_kernel_region(0, 0, width, height);
    assert(fbdev_take_present_regions(&regions) && regions.damage.count == 1 &&
           regions.damage.regions[0].width == width && regions.damage.regions[0].height == height);
    assert(fbdev_set_present_target(&firmware));
    fbdev_present_kernel_region(2, 2, 4, 4);
    assert(fbdev_take_present_regions(&regions) && !regions.damage.count);
    fbdev_kms_arm();
    assert(!fbdev_set_present_target(&native));
    const auto native_epoch = fbdev_direct_presentation_epoch();
    first_writer.emplace();
    second_writer.emplace();
    assert(first_writer->ready() && second_writer->ready());
    on_sleep = [] {
        assert(!FbdevNativeAccess().ready());
        assert(!fbdev_direct_presentation_epoch());
        assert(fbdev_kms_acquire(nullptr) == -EBUSY);
        if (sleeps == 1)
            first_writer.reset();
        else
            second_writer.reset();
    };
    struct Scanout { FrameBufferConfig *target; uint64_t bytes; } scanout{&firmware, bytes};
    xj380_drm::Card card;
    xj380_drm::OpenFile master;
    assert(card.initialize(width, height, {&scanout, fbdev_kms_acquire, fbdev_kms_release,
        [](void *context, const xj380_drm::Framebuffer &frame, uint64_t &completed) {
            assert(!g_fbdev.damage_lock.held && !first_writer && !second_writer);
            completed = nanoTime();
            const auto &output = *static_cast<Scanout *>(context);
            return xj380_drm::present_gop(*output.target, output.bytes, frame);
        }}));
    assert(card.claim_primary(master) && fbdev_direct_presentation_epoch() == native_epoch);
    const xj380_drm::Framebuffer first_frame{backing.data(), bytes, {width, height, pitch, 0, xj380_drm::xrgb8888}};
    // SETCRTC submits a frame without requesting a flip event.
    const int modeset = card.present(master, 1, first_frame, false, 0);
    if (modeset) std::fprintf(stderr, "first SETCRTC scanout returned %d\n", modeset);
    assert(modeset == 0 && sleeps == 2 && card.current_framebuffer() == 1);
    on_sleep = nullptr;
    const auto kms_pixels = gop;
    assert(fbdev_kms_acquire(nullptr) == -EBUSY && fbdev_direct_presentation_epoch() == 0);
    assert(!FbdevNativeAccess().ready()); // the overlay and input workers must defer too
    fbdev_present_region(0, 0, width, height);
    assert(!fbdev_present_kernel_region_observed(0, 0, width, height));
    assert(gop == kms_pixels && !fbdev_take_present_damage(&damage) && !fbdev_kms_take_restore());
    card.close(master);
    assert(fbdev_kms_take_restore() && !fbdev_kms_take_restore());
    assert(fbdev_direct_presentation_epoch() == native_epoch + 2);

    // Timeout must neither publish a KMS frame nor discard pins belonging to
    // native writers that have not returned yet. A later acquire can recover.
    first_writer.emplace();
    on_sleep = [] { assert(!FbdevNativeAccess().ready() && first_writer); };
    assert(card.claim_primary(master));
    const uint64_t before_timeout = nanoTime();
    assert(card.present(master, 1, first_frame, false, 0) == -EBUSY);
    assert(nanoTime() - before_timeout >= 100'000'000 && nanoTime() - before_timeout < 110'000'000);
    assert(!card.current_framebuffer() && gop == kms_pixels && fbdev_kms_take_restore());
    assert(FbdevNativeAccess().ready() && fbdev_direct_presentation_epoch() > native_epoch + 2);
    preemptible = false;
    const unsigned before = sleeps;
    assert(card.present(master, 1, first_frame, false, 0) == -EBUSY && sleeps == before);
    preemptible = true;
    assert(fbdev_kms_take_restore() && FbdevNativeAccess().ready());
    first_writer.reset();
    on_sleep = nullptr;
    assert(card.present(master, 1, first_frame, false, 0) == 0 && sleeps == before);
    card.close(master);
    assert(fbdev_kms_take_restore());

    for (unsigned y = 0; y < height; ++y)
        memset(gop.data() + y * pitch, 0, width * 4); // former display owner's visible pixels
    fbdev_present_region(0, 0, width, height);
    expect(1, 0, 0, width, height);
    assert(gop == expected);
    std::puts("fbdev output: routing, page selection, clipped damage, pitch and publication provenance passed");
    std::puts("PASS fbdev exact regions: disjoint, safe merge, overflow, full recovery and target switch");
}
'''
        with tempfile.TemporaryDirectory(prefix='xj380-fbdev-output-') as folder:
            work = Path(folder)
            (work / 'output.cpp').write_text(harness)
            compile_with_ninja(work, [compiler, '-std=c++17', '-O2', '-g', '-Wall', '-Wextra', '-Werror',
                               '-fno-builtin', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                               '-fno-pie', '-no-pie', '-idirafter', str(ROOT / 'include'), str(work / 'output.cpp'),
                               str(ROOT / 'driver/drm/xj380_drm.cpp'),
                               '-o', str(work / 'output')])
            subprocess.run([work / 'output'], check=True, timeout=30,
                           env={**os.environ, 'ASAN_OPTIONS': os.environ.get('XJ380_HARNESS_ASAN_OPTIONS',
                                                                           'detect_leaks=1'),
                                'UBSAN_OPTIONS': 'halt_on_error=1'})


if __name__ == '__main__':
    unittest.main()
