# SPDX-License-Identifier: Apache-2.0
"""Exercise detector semantics and the fixed comparison table on real Linux."""
import errno
import os
from pathlib import Path
import platform
import subprocess
import tempfile
import unittest

from test_elf_loader import function

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(platform.system() == "Linux" and platform.machine() == "x86_64",
                     "XJ380 syscall contracts use the Linux x86-64 ABI")
class LinuxAbiDetectorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix="xj380-detector-tests-")
        cls.addClassCleanup(cls.temporary.cleanup)
        cls.work = Path(cls.temporary.name)
        source = (ROOT / "linux_abi_detector.c").read_text()
        markers = ["static int add(", "static const char *arch_name(", "static int seen(",
                   "static void free_syscalls(", "static int load_syscalls(", "static int export_syscalls(",
                   "static void filter_filesystem_syscalls("]
        (cls.work / "detector_tables.inc").write_text("\n\n".join(function(source, item) for item in markers))
        (cls.work / "detector_paths.inc").write_text("\n\n".join(function(source, item) for item in (
            "static int create_probe_file(", "static long path_probe_result(", "static long test_path_syscall(")))
        cls.binary = cls.work / "detector-tests"
        subprocess.run([os.environ.get("CC", "clang"), "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra",
                        "-Werror", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                        "-I", str(cls.work), "-I", str(ROOT / "tests"),
                        str(ROOT / "tests/linux_abi_detector_harness.c"), "-o", str(cls.binary)], check=True)

    def invoke(self, *arguments):
        return subprocess.run([str(self.binary), *arguments], cwd=self.work, capture_output=True, text=True,
                              timeout=15, env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0:halt_on_error=1",
                                               "UBSAN_OPTIONS": "halt_on_error=1"})

    def test_six_file_syscalls_validate_real_linux_semantics(self):
        for name, number in (("lseek", 8), ("ftruncate", 77), ("fsync", 74), ("fdatasync", 75),
                             ("fadvise64", 221), ("sync_file_range", 277)):
            with self.subTest(name=name):
                result = self.invoke("contract", name, str(number))
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn("result=0 errno=0 detail=", result.stdout)

    def test_positive_return_without_correct_semantics_cannot_pass(self):
        # getpid succeeds, but cannot implement lseek's offset contract.
        result = self.invoke("contract", "lseek", "39")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("detail=seek.hole:", result.stdout)
        self.assertIn(f"errno={errno.EIO}", result.stdout)

    def test_enosys_survives_fixture_cleanup(self):
        result = self.invoke("contract", "fadvise64", str(0x7ffffffe))
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn(f"errno={errno.ENOSYS}", result.stdout)
        self.assertIn("detail=advice.valid:", result.stdout)

    def test_path_enosys_survives_fixture_cleanup(self):
        for name in ("mkdir", "mkdirat", "rmdir", "unlink", "unlinkat", "rename", "renameat", "renameat2",
                     "link", "linkat", "symlink", "symlinkat", "mknod", "mknodat", "fchown", "fchdir"):
            with self.subTest(name=name):
                result = self.invoke("path", name, str(0x7ffffffe))
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn(f"errno={errno.ENOSYS}", result.stdout)

    def test_fixed_table_roundtrip_and_filesystem_scope(self):
        table = self.work / "table.txt"
        header = "linux-abi-syscalls-v1 x86_64 64\n"
        table.write_text(header + "8 lseek\n39 getpid\n277 sync_file_range\n")
        result = self.invoke("table", str(table))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual((self.work / "export.txt").read_text(), table.read_text())
        result = self.invoke("table", str(table), "--fs")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual((self.work / "export.txt").read_text(), header + "8 lseek\n277 sync_file_range\n")

    def test_invalid_or_mismatched_tables_are_rejected(self):
        header = "linux-abi-syscalls-v1 x86_64 64\n"
        invalid = ["", header, "linux-abi-syscalls-v1 aarch64 64\n8 lseek\n",
                   "linux-abi-syscalls-v1 x86_64 32\n8 lseek\n", header + "-1 read\n",
                   header + "2147483648 read\n", header + "8 lseek extra\n", header + "8 read;bad\n",
                   header + "8 lseek\n8 read\n", header + "8 lseek\n9 lseek\n", header + "8\n"]
        for content in invalid:
            with self.subTest(content=content):
                table = self.work / "invalid.txt"
                table.write_text(content)
                result = self.invoke("table", str(table))
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
