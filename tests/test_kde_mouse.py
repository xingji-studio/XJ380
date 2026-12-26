"""Validate the Linux mouse event format, independent readers and DRM handoff."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from ninja_compile import compile_with_ninja

ROOT = Path(__file__).resolve().parents[1]


class KdeMouseTests(unittest.TestCase):
    def test_linux_evdev_event_stream(self):
        with tempfile.TemporaryDirectory(prefix="xj380-kde-mouse-stream-") as directory:
            work = Path(directory)
            binary = work / "mouse"
            compile_with_ninja(work, [
                os.environ.get("CXX", "clang++"), "-std=c++17", "-g", "-O1",
                "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined", "-fno-sanitize-recover=all",
                "-idirafter", str(ROOT / "include"), str(ROOT / "tests/kde_mouse_stream_harness.cpp"),
                "-o", str(binary),
            ])
            subprocess.run([str(binary)], check=True, timeout=15)
