# SPDX-License-Identifier: Apache-2.0
"""Run production file mmap with injected data-frame and page-table failures."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from ninja_compile import compile_with_ninja
from test_elf_loader import function

ROOT = Path(__file__).resolve().parents[1]


class FileMmapOomTests(unittest.TestCase):
    def test_file_copy_requires_a_complete_mapping(self):
        provider = ROOT / "OpenXJ380"
        vfs = (provider / "driver/fs/vfs/vfs.cpp").read_text()
        paging = (provider / "kernel/memory/page.cpp").read_text()
        checked = "bool page_map_new_user_range("
        pieces = [function(paging, checked)] if checked in paging else []
        pieces.append(function(vfs, "void *general_map("))
        with tempfile.TemporaryDirectory(prefix="xj380-file-mmap-oom-") as temporary:
            work = Path(temporary)
            (work / "production.inc").write_text("\n\n".join(pieces))
            binary = work / "file-mmap-oom"
            compile_with_ninja(work, ["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-variable",
                                     "-I", str(work), str(ROOT / "tests/file_mmap_oom_harness.cpp"),
                                     "-o", str(binary)])
            subprocess.run([str(binary)], cwd=work, check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
