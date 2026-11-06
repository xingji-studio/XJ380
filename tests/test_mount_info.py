"""Exercise the product mount query with real handler code and host VFS adapters."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class MountInfoTests(unittest.TestCase):
    def test_mount_identity_capacity_errors_and_user_memory(self):
        compiler = shutil.which("g++")
        if not compiler:
            self.skipTest("A host C++ compiler is required")
        self.assertEqual((ROOT / "include/xmount.h").read_bytes(),
                         (ROOT / "user/xapi/include/xmount.h").read_bytes())
        source = (ROOT / "special/xfile.cpp").read_text()
        with tempfile.TemporaryDirectory(prefix="xj380-mount-info-") as directory:
            work = Path(directory)
            (work / "xmount.h").write_bytes((ROOT / "include/xmount.h").read_bytes())
            (work / "mount_info.inc").write_text(source[source.index("uint64_t do_xapi_QueryMountInfo("):])
            binary = work / "mount-info"
            subprocess.run([compiler, "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
                            "-I", str(work), str(ROOT / "tests/mount_info_harness.cpp"), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=30,
                           env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0", "UBSAN_OPTIONS": "halt_on_error=1"})


if __name__ == "__main__":
    unittest.main()
