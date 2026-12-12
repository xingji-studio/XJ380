# SPDX-License-Identifier: Apache-2.0
"""Compile production file syscall contracts against observable platform seams."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_elf_loader import function

ROOT = Path(__file__).resolve().parents[1]


class FileSyscallContractTests(unittest.TestCase):
    def test_offsets_signed_lengths_types_and_sync_validation(self):
        source = (ROOT / "OpenXJ380/kernel/syscall/sys.cpp").read_text()
        header = (ROOT / "OpenXJ380/include/syscall/syscall.h").read_text()
        markers = ["static bool add_u64_i64(", "sys_(lseek,", "sys_(ftruncate,"]
        if "static uint64_t sync_open_file(" in source:
            markers.append("static uint64_t sync_open_file(")
        markers += ["sys_(fsync,", "sys_(fadvise64,", "sys_(sync_file_range,"]
        rename = "sys_(renameat2," in source
        if rename:
            markers.append("sys_(renameat2,")
        with tempfile.TemporaryDirectory(prefix="xj380-fs-contract-") as directory:
            work = Path(directory)
            macros = header[header.index("#define __EXPAND_PARAMS"):header.index("// arch_prctl")]
            (work / "syscall_macros.inc").write_text(macros)
            (work / "fs_syscalls.inc").write_text("\n\n".join(function(source, marker) for marker in markers))
            binary = work / "fs-contract"
            subprocess.run([os.environ.get("CXX", "clang++"), "-std=gnu++17", "-O1", "-g",
                            "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
                            "-Wno-unused-variable", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                            *(["-DTEST_RENAMEAT2"] if rename else []), "-I", str(work),
                            str(ROOT / "tests/fs_syscall_contract_harness.cpp"), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=15,
                           env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0:halt_on_error=1",
                                "UBSAN_OPTIONS": "halt_on_error=1"})


if __name__ == "__main__":
    unittest.main()
