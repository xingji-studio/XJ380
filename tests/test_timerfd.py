# SPDX-License-Identifier: Apache-2.0
"""Exercise the production timerfd with a deterministic boot clock."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from linux_abi_test_support import without_includes
from ninja_compile import compile_with_ninja

ROOT = Path(__file__).resolve().parents[1]


class TimerFdTests(unittest.TestCase):
    def test_precise_timer_arming_poll_and_read(self):
        with tempfile.TemporaryDirectory(prefix="xj380-timerfd-") as directory:
            work = Path(directory)
            provider = ROOT / "OpenXJ380"
            adapters = (ROOT / "tests/eventfd_harness.cpp").read_text().split('#include "eventfd.inc"')[0]
            (work / "fd_adapters.inc").write_text(adapters)
            vfs = (provider / "include/fs/vfs/vfs.h").read_text()
            (work / "vfs_types.inc").write_text(
                vfs[vfs.index("typedef errno_t (*vfs_mount_t)"):vfs.index("enum {")] +
                vfs[vfs.index("typedef struct vfs_callback {"):vfs.index("typedef struct vfs_filesystem {")])
            (work / "timerfd_api.inc").write_text(without_includes(provider / "include/task/timerfd.h"))
            (work / "timerfd.inc").write_text(without_includes(provider / "kernel/task/timerfd.cpp"))
            binary = work / "timerfd"
            compile_with_ninja(work, [os.environ.get("CXX", "clang++"), "-std=c++17", "-pthread", "-O1", "-g",
                                     "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                                     "-I", str(work), str(ROOT / "tests/timerfd_harness.cpp"), "-o", str(binary)])
            subprocess.run([str(binary)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
