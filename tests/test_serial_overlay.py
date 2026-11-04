"""Execute the real serial overlay renderer with guarded framebuffer memory."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def function(source, marker):
    start = source.index(marker)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


class SerialOverlayTests(unittest.TestCase):
    def test_rendering_is_preemptible_and_concurrent_damage_survives(self):
        source = (ROOT / "special/serial_overlay.cpp").read_text()
        production = source[source.index("namespace\n{"):]
        wrapper = function((ROOT / "kmod/graphics/graphics.cpp").read_text(),
                           "void serial_show_screen_overlay_now()")
        harness = r'''
#include <array>
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
static thread_local bool irq_enabled = true, fmt_held, serial_held;
static thread_local unsigned spin_depth, preemption_depth;
static bool scheduling_ready;
static std::atomic<bool> modal, displayed;
static std::atomic<unsigned> permission_checks, block_on_permission_check;
static std::atomic<size_t> pixel_writes;
static std::atomic<bool> pause_first_pixel;
static std::mutex pause_mutex;
static std::condition_variable pause_condition;
static bool render_paused, continue_render;
static std::array<uint8_t, 640 * 480 * 4> video{};
static uint8_t font_bytes[256 * 16];
#define _binary___font_hankaku_bin_start font_bytes[0]
#define DEVELOP_MODE_SERIAL_OUTPUT 1
struct spin_t { std::mutex mutex; bool saved_irq; };
#define SPIN_INIT {}
static void spin_init(spin_t *) { assert(spin_depth == 0); }
static void spin_lock(spin_t *lock)
{
    bool flags = irq_enabled;
    irq_enabled = false;
    lock->mutex.lock();
    lock->saved_irq = flags;
    ++spin_depth;
}
static void spin_unlock(spin_t *lock)
{
    assert(spin_depth);
    bool flags = lock->saved_irq;
    --spin_depth;
    lock->mutex.unlock();
    irq_enabled = flags;
}
static bool are_interrupts_enabled() { return irq_enabled; }
static bool scheduler_is_enabled() { return scheduling_ready && preemption_depth == 0; }
static uint64_t scheduler_disable_depth() { return preemption_depth; }
static bool permissions_modal_active()
{
    unsigned number = ++permission_checks;
    if (block_on_permission_check && number == block_on_permission_check) modal = true;
    return modal;
}
static bool graphics_permissions_active() { return displayed; }
static void *checked_memcpy(void *to, const void *from, size_t count)
{
    if (spin_depth) assert(count <= 2048); // Metadata only, never image-sized copies.
    return std::memcpy(to, from, count);
}
static void pixel_write(size_t offset)
{
    assert(spin_depth == 0 && irq_enabled && preemption_depth == 0 && scheduling_ready);
    assert(!fmt_held && !serial_held && offset + 4 <= video.size());
    ++pixel_writes;
    if (pause_first_pixel.exchange(false))
    {
        std::unique_lock<std::mutex> lock(pause_mutex);
        render_paused = true;
        pause_condition.notify_all();
        pause_condition.wait(lock, [] { return continue_render; });
    }
}
// Only the pointer arithmetic used immediately before the real four pixel
// stores invokes this hook. Bounds/null checks do not count as rendering.
struct VideoAddress
{
    uint8_t *operator+(size_t offset) const { pixel_write(offset); return video.data() + offset; }
    bool operator==(std::nullptr_t) const { return false; }
};
enum class PixelFormat { kRGBR, kBGRR };
struct FrameBufferConfig
{
    VideoAddress frame_buffer;
    uint32_t pixels_per_scan_line, horizontal_resolution, vertical_resolution;
    PixelFormat pixel_format;
};
using std::strlen;
#define memcpy checked_memcpy
''' + production + "\n" + wrapper + r'''
#undef memcpy
int main()
{
    FrameBufferConfig framebuffer{{}, 640, 640, 480, PixelFormat::kRGBR};
    std::memset(font_bytes, 0xff, sizeof(font_bytes));
    irq_enabled = false;
    scheduling_ready = false;
    serial_overlay_init(framebuffer);
    fmt_held = serial_held = true;
    serial_output_observer("boot retained\n");
    serial_output_observer(nullptr);
    serial_overlay_redraw();
    serial_overlay_redraw_part(0, 0, 640, 480);
    serial_overlay_show_now();
    assert(pixel_writes == 0 && !g_rendering);
    fmt_held = serial_held = false;
    irq_enabled = true;
    serial_overlay_show_now();
    assert(pixel_writes == 0); // Boot scheduler gate still closed.
    scheduling_ready = true;
    preemption_depth = 1;
    serial_overlay_show_now();
    assert(pixel_writes == 0);
    preemption_depth = 0;
    serial_show_screen_overlay_now();
    assert(pixel_writes > 60000 && g_rendered_generation == g_generation && !g_rendering);
    size_t clean = pixel_writes;
    serial_show_screen_overlay_now();
    assert(pixel_writes == clean);

    modal = true;
    serial_output_observer("permission waits\n");
    serial_show_screen_overlay_now();
    assert(pixel_writes == clean && g_rendered_generation != g_generation);
    modal = false; displayed = true;
    serial_show_screen_overlay_now();
    assert(pixel_writes == clean); // Visible trusted UI outlives its request.
    displayed = false;
    serial_show_screen_overlay_now();
    assert(pixel_writes > clean);

    clean = pixel_writes;
    serial_output_observer("approval appeared during snapshot formatting\n");
    permission_checks = 0;
    block_on_permission_check = 3;
    serial_show_screen_overlay_now();
    assert(pixel_writes == clean && modal && !g_rendering && g_rendered_generation != g_generation);
    block_on_permission_check = 0;
    modal = false;
    serial_show_screen_overlay_now();
    assert(pixel_writes > clean);

    serial_output_observer("old frame\n");
    pause_first_pixel = true;
    std::thread renderer([] { serial_show_screen_overlay_now(); });
    {
        std::unique_lock<std::mutex> lock(pause_mutex);
        pause_condition.wait(lock, [] { return render_paused; });
    }
    // The renderer has released its metadata spin lock before writing pixels.
    // Another CPU appends under serial/fmt IRQ scopes without drawing anything.
    clean = pixel_writes;
    irq_enabled = false;
    fmt_held = serial_held = true;
    serial_output_observer("concurrent new record\n");
    serial_output_observer(nullptr);
    serial_overlay_redraw_part(0, 0, 640, 480);
    serial_overlay_redraw();
    assert(pixel_writes == clean);
    fmt_held = serial_held = false;
    irq_enabled = true;
    serial_show_screen_overlay_now();
    assert(pixel_writes == clean); // No second writer while the first is active.
    {
        std::lock_guard<std::mutex> lock(pause_mutex);
        continue_render = true;
    }
    pause_condition.notify_all();
    renderer.join();
    assert(!g_rendering && g_rendered_generation != g_generation);
    clean = pixel_writes;
    serial_show_screen_overlay_now();
    assert(pixel_writes > clean && g_rendered_generation == g_generation);
    clean = pixel_writes;
    serial_show_screen_overlay_now();
    assert(pixel_writes == clean);

    std::string oversized(5000, 'x');
    oversized += "TAIL";
    irq_enabled = false; fmt_held = true;
    serial_output_observer(oversized.c_str());
    serial_output_observer(nullptr);
    assert(pixel_writes == clean && !irq_enabled && spin_depth == 0);
    fmt_held = false; irq_enabled = true;
    assert(g_log_size == kOverlayLogBytes && g_log_head == 0);
    assert(std::memcmp(g_log + kOverlayLogBytes - 4, "TAIL", 4) == 0);
    serial_show_screen_overlay_now();
    assert(g_rendered_generation == g_generation && spin_depth == 0 && irq_enabled);
    std::puts("Real overlay pixels are IRQ-enabled/lock-free; serial append and concurrent dirty state PASS");
}
'''
        with tempfile.TemporaryDirectory(prefix="xj380-serial-overlay-") as temporary:
            work = Path(temporary)
            (work / "overlay.cpp").write_text(harness)
            binary = work / "overlay"
            subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-pthread", "-fno-pie", "-no-pie", "-fsanitize=address,undefined",
                            "-fno-omit-frame-pointer", str(work / "overlay.cpp"), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=15,
                           env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0:halt_on_error=1",
                                "UBSAN_OPTIONS": "halt_on_error=1"})


if __name__ == "__main__":
    unittest.main()
