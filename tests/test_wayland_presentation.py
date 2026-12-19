# SPDX-License-Identifier: Apache-2.0
"""Exercise presentation feedback against the production wire server."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from ninja_compile import compile_with_ninja

ROOT = Path(__file__).resolve().parents[1]


class PresentationTests(unittest.TestCase):
    def test_production_feedback_lifecycle(self):
        with tempfile.TemporaryDirectory(prefix="xj380-presentation-") as directory:
            work = Path(directory)
            program = work / "presentation"
            compile_with_ninja(work, [os.environ.get("CXX", "clang++"), "-std=c++17", "-O1", "-g",
                                     "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                                     "-fno-omit-frame-pointer", str(ROOT / "tests/wayland_presentation.cpp"),
                                     str(ROOT / "OpenXJ380/user/wayland/server.cpp"), "-o", str(program)])
            result = subprocess.run([str(program)], capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
