# SPDX-License-Identifier: Apache-2.0
"""Exercise the production wire server's surface roles, pixels and input."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from ninja_compile import compile_with_ninja

ROOT = Path(__file__).resolve().parents[1]


class SurfaceTreeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix="xj380-surface-tree-")
        cls.addClassCleanup(cls.temporary.cleanup)
        work = Path(cls.temporary.name)
        cls.program = work / "surface-tree"
        compile_with_ninja(work, [os.environ.get("CXX", "clang++"), "-std=c++17", "-O1", "-g",
                                 "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                                 "-fno-omit-frame-pointer", str(ROOT / "tests/wayland_surface_tree.cpp"),
                                 str(ROOT / "OpenXJ380/user/wayland/server.cpp"), "-o", str(cls.program)])

    def test_production_surface_tree(self):
        for scenario in ("sync", "desync", "stack", "lifetime", "invalid", "popup", "positioner", "input",
                         "nested-order", "alpha-scale", "negative", "orphan", "pending", "bounds", "popup-grab",
                         "popup-invalid", "region", "callbacks", "buffer-destroy", "snapshot-destroy",
                         "desync-release", "restack-invalid", "implicit-grab", "gpu-capture", "popup-placement",
                         "single-pixel", "single-lifetime", "single-alpha", "viewport-sync", "viewport-duplicate",
                         "viewport-no-surface", "viewport-dead-destroy", "viewport-bad-value", "viewport-bad-size",
                         "viewport-outside", "viewport-null", "viewport-crop", "viewport-scale-source",
                         "viewport-input", "viewport-unset", "viewport-destroy", "viewport-source-only",
                         "viewport-fractional", "viewport-gpu", "viewport-sync-destroy"):
            with self.subTest(scenario=scenario):
                result = subprocess.run([str(self.program), scenario], capture_output=True, text=True, timeout=15)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
