# SPDX-License-Identifier: Apache-2.0
"""Execute production pidfd callbacks and waitid claims with checked host seams."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from test_elf_loader import function
from ninja_compile import compile_with_ninja

ROOT = Path(__file__).resolve().parents[1]


class PidfdWaitidTests(unittest.TestCase):
    def test_lifecycle_wait_claims_nonblocking_faults_and_groups(self):
        with tempfile.TemporaryDirectory(prefix="xj380-pidfd-waitid-") as temporary:
            work = Path(temporary)
            source = (ROOT / "OpenXJ380/kernel/task/pidfd.cpp").read_text()
            (work / "pidfd.inc").write_text(re.sub(r"^#include.*\n", "", source, flags=re.M))
            header = (ROOT / "OpenXJ380/include/fs/vfs/vfs.h").read_text()
            types = header[header.index("typedef errno_t (*vfs_mount_t)"):header.index("enum {")]
            types += header[header.index("typedef struct vfs_callback {"):header.index("typedef struct vfs_filesystem {")]
            (work / "vfs_types.inc").write_text(types)
            source = (ROOT / "OpenXJ380/kernel/syscall/sys.cpp").read_text()
            start = source.index("struct LinuxWaitSiginfo")
            helpers = source[start:source.index("sys_(waitid,", start)]
            markers = ("static bool wait4_pid_matches(", "static bool wait4_has_child(",
                       "static pcb_t wait4_find_zombie_child(", "static void wait_release_child(",
                       "sys_(waitid,", "sys_(pidfd_open,")
            handlers = [function(source, marker) for marker in markers]
            status = (ROOT / "OpenXJ380/include/task/exit_status.h").read_text()
            (work / "waitid.inc").write_text(status + "\n" + helpers + "\n" + "\n".join(handlers))
            binary = work / "pidfd-waitid"
            compile_with_ninja(work, ["clang++", "-std=gnu++17", "-pthread", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                            "-Wno-c99-designator", "-Wno-unused-function", "-fsanitize=address,undefined",
                            "-fno-omit-frame-pointer", "-I", str(work),
                            str(ROOT / "tests/pidfd_waitid_harness.cpp"), "-o", str(binary)])
            subprocess.run([str(binary)], check=True, timeout=20, env={**os.environ,
                "ASAN_OPTIONS": os.environ.get("XJ380_HARNESS_ASAN_OPTIONS", "detect_leaks=1:halt_on_error=1"),
                "UBSAN_OPTIONS": "halt_on_error=1"})


if __name__ == "__main__":
    unittest.main()
