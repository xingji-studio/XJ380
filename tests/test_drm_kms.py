"""Exercise the production fixed-mode DRM core without opening a display."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from ninja_compile import compile_with_ninja

ROOT = Path(__file__).resolve().parents[1]


class DrmKmsTests(unittest.TestCase):
    def test_legacy_cursor_and_dpms_ioctls_after_first_scanout(self):
        with tempfile.TemporaryDirectory(prefix="xj380-drm-ioctl-") as directory:
            work = Path(directory)
            binary = work / "drm_ioctl"
            compile_with_ninja(work, [
                os.environ.get("CXX", "clang++"), "-std=gnu++17", "-g", "-O1",
                "-ffreestanding", "-nostdinc", "-fshort-wchar", "-fno-exceptions", "-fno-rtti",
                "-fsanitize=undefined", "-fno-sanitize-recover=all",
                "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                "-Wno-writable-strings", "-Wno-macro-redefined",
                "-I", str(ROOT / "OpenXJ380/include"), "-I", str(ROOT / "include"),
                str(ROOT / "tests/drm_kms_ioctl_harness.cpp"), "-o", str(binary),
            ])
            subprocess.run([str(binary)], check=True, timeout=15)

    def test_scanout_layout_master_and_events(self):
        with tempfile.TemporaryDirectory(prefix="xj380-drm-kms-") as directory:
            work = Path(directory)
            binary = work / "drm_kms"
            compile_with_ninja(work, [
                os.environ.get("CXX", "clang++"), "-std=c++17", "-g", "-O1",
                "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                "-fno-sanitize-recover=all", "-idirafter", str(ROOT / "include"),
                str(ROOT / "tests/drm_kms_harness.cpp"), str(ROOT / "driver/drm/xj380_drm.cpp"),
                "-o", str(binary),
            ])
            subprocess.run([str(binary)], check=True, timeout=15)


if __name__ == "__main__":
    unittest.main()
