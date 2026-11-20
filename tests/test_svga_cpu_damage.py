"""Exercise VMware CPU scanout damage handling from the production method."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class SvgaCpuDamageTests(unittest.TestCase):
    def test_interior_damage_updates_moved_cursor_pixels(self):
        compiler = shutil.which("g++")
        if not compiler:
            self.skipTest("A host C++ compiler is required")

        source = (ROOT / "kmod/graphics/gpu/vmware_svga.cpp").read_text()
        helper_start = source.index("uint32_t bgra(")
        helper_end = source.index("\n} // namespace", helper_start)
        helpers = source[helper_start:helper_end]
        method_start = source.index("G2DStatus VmwareSvga::present_cpu(")
        method_end = source.index("\nG2DStatus VmwareSvga::copy_primary(", method_start)
        method = source[method_start:method_end].replace(
            "VmwareSvga::present_cpu", "TestVmwareSvga::present_cpu", 1
        )

        harness = r"""#include <vmware_svga.h>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace gpu {
""" + helpers + r"""
class TestVmwareSvga
{
  public:
    explicit TestVmwareSvga(uint32_t width, uint32_t height)
        : width_(width), height_(height), pitch_(width * sizeof(uint32_t)),
          vram_(reinterpret_cast<volatile uint8_t *>(calloc(width * height, sizeof(uint32_t))))
    {
        assert(vram_ != nullptr);
    }

    ~TestVmwareSvga()
    {
        free(cpu_shadow_);
        free(const_cast<uint8_t *>(vram_));
    }

    G2DStatus execute(const uint32_t *words, uint32_t count)
    {
        commands.assign(words, words + count);
        return G2D_OK;
    }

    uint32_t pixel(uint32_t x, uint32_t y) const
    {
        const auto *pixels = reinterpret_cast<volatile const uint32_t *>(vram_);
        return pixels[y * width_ + x];
    }

    std::vector<uint32_t> commands;
    bool healthy_{true};
    uint32_t width_{}, height_{}, pitch_{}, framebuffer_offset_{}, pending_fence_{};
    volatile uint8_t *vram_{};
    uint32_t *cpu_shadow_{};
    uint64_t cpu_shadow_bytes_{};
    bool cpu_shadow_valid_{};

    G2DStatus present_cpu(const G2DSurfaceView &source, const G2DRect *damage);
};
""" + method + r"""
} // namespace gpu

int main()
{
    constexpr uint32_t width = 12, height = 8;
    std::vector<uint32_t> pixels(width * height, 0xff202020);
    pixels[2 * width + 4] = 0xffe01020; // Cursor before movement.
    G2DSurfaceView source{};
    source.desc = {width, height, uint64_t(width) * sizeof(uint32_t), G2D_BGRA8888, G2D_ALPHA_OPAQUE};
    source.pixels = pixels.data();
    source.bytes = pixels.size() * sizeof(uint32_t);
    source.access = G2D_ACCESS_READ;

    gpu::TestVmwareSvga display(width, height);
    assert(display.present_cpu(source, nullptr) == G2D_OK);
    assert((display.commands == std::vector<uint32_t>{1, 0, 0, width, height}));
    assert(display.pixel(4, 2) == 0xffe01020);

    // Move the cursor inside an interior damage rectangle whose right edge is
    // strictly before the screen edge. The old and new locations must both be
    // copied from the source into scanout and emitted as one bounded update.
    display.commands.clear();
    pixels[2 * width + 4] = 0xff202020;
    pixels[3 * width + 5] = 0xffe01020;
    const G2DRect cursor_damage{3, 1, 5, 4}; // x2=8 while width=12.
    assert(display.present_cpu(source, &cursor_damage) == G2D_OK);
    assert(display.pixel(4, 2) == 0xff202020);
    assert(display.pixel(5, 3) == 0xffe01020);
    assert(display.pixel(2, 2) == 0xff202020);
    assert((display.commands == std::vector<uint32_t>{1, 4, 2, 2, 2}));

    // A later isolated interior pixel also uses the scan rectangle's sentinel.
    display.commands.clear();
    pixels[6 * width + 7] = 0xff123456;
    const G2DRect interior_damage{6, 5, 3, 2}; // x2=9 while width=12.
    assert(display.present_cpu(source, &interior_damage) == G2D_OK);
    assert(display.pixel(7, 6) == 0xff123456);
    assert((display.commands == std::vector<uint32_t>{1, 7, 6, 1, 1}));

    std::puts("VMware CPU scanout: interior damage and old/new cursor pixels PASS");
}
"""

        with tempfile.TemporaryDirectory(prefix="xj380-svga-cpu-damage-") as directory:
            work = Path(directory)
            (work / "cpu_damage.cpp").write_text(harness)
            binary = work / "cpu_damage"
            subprocess.run(
                [compiler, "-std=gnu++17", "-O1", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=address,undefined", "-fno-pie", "-no-pie",
                 "-I", str(ROOT / "kmod/graphics/gpu"), "-idirafter", str(ROOT / "include"),
                 str(work / "cpu_damage.cpp"), "-o", str(binary)],
                check=True, timeout=30,
            )
            environment = os.environ.copy()
            environment["ASAN_OPTIONS"] = "detect_leaks=1"
            environment["UBSAN_OPTIONS"] = "halt_on_error=1"
            subprocess.run([str(binary)], check=True, timeout=10, env=environment)


if __name__ == "__main__":
    unittest.main()
