"""Exercise production damage queuing and composition with host device adapters."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class SheetDamageTests(unittest.TestCase):
    def test_regions_bounded_capture_lifetime_and_continuous_writers(self):
        compiler = shutil.which("g++")
        if not compiler:
            self.skipTest("A host C++ compiler is required")
        source = (ROOT / "graphics/sheet.cpp").read_text()
        queue = source[source.index("typedef struct"):source.index("static size_t sheet_buffer_bytes(")]
        contains = source[source.index("bool sheet_contains("):source.index("void setBX(")]
        deletion = source[source.index("void delete_sheet("):source.index("static bool is_raiseable_window_sheet(")]
        compose = source[source.index("static bool clip_refresh_region("):source.index("uint32_t get_hor()")]
        with tempfile.TemporaryDirectory(prefix="xj380-sheet-damage-") as directory:
            tmp = Path(directory)
            (tmp / "sheet_damage_production.inc").write_text(queue + "\n" + contains + "\n" + deletion + "\n" + compose)
            binary = tmp / "damage-test"
            subprocess.run([compiler, "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                            "-Wno-unused-function", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                            "-fno-pie", "-no-pie", "-I", str(tmp), "-idirafter", str(ROOT / "include"),
                            str(ROOT / "tests/sheet_damage_harness.cpp"),
                            str(ROOT / "kmod/graphics/gpu/managed_compositor.cpp"),
                            str(ROOT / "tests/graphics_perf_disabled.cpp"),
                            str(ROOT / "kernel/graphics2d/surface.cpp"),
                            str(ROOT / "kernel/graphics2d/cpu.cpp"),
                            str(ROOT / "kernel/graphics2d/driver.cpp"),
                            str(ROOT / "kernel/graphics2d/execution.cpp"),
                            "-Wl,--wrap=g2d_surface_create", "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=60,
                           env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0", "UBSAN_OPTIONS": "halt_on_error=1"})


if __name__ == "__main__":
    unittest.main()
