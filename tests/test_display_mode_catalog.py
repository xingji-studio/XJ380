import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class DisplayModeCatalogTests(unittest.TestCase):
    def test_gop_catalog_filters_invalid_modes_and_marks_current_mode(self):
        compiler = shutil.which("g++")
        if not compiler:
            self.skipTest("A host C++ compiler is required")
        with tempfile.TemporaryDirectory(prefix="xj380-display-mode-") as folder:
            binary = Path(folder) / "display-mode"
            subprocess.run(
                [
                    compiler,
                    "-std=gnu++17",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-I",
                    str(ROOT / "include"),
                    "-I",
                    str(ROOT / "OpenXJ380/include"),
                    str(ROOT / "tests/display_mode_catalog_harness.cpp"),
                    "-o",
                    str(binary),
                ],
                check=True,
                timeout=60,
            )
            subprocess.run([binary], check=True, timeout=10)
