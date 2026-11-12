#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Production ATAPI PIO and ATA read/write paths against scripted port I/O."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
from test_ahci_flush import function


ROOT = Path(__file__).resolve().parents[1]


class IdeAtapiTests(unittest.TestCase):
    def test_production_string_io_primitive(self):
        with tempfile.TemporaryDirectory(prefix="xj380-insw-") as temporary:
            work = Path(temporary)
            source = (ROOT / "OpenXJ380/kernel/cpu/common.cpp").read_text()
            body = function(source, "void insw(")
            self.assertIn(': "memory"', body)
            (work / "insw.cpp").write_text("#include <stdint.h>\n" + body)
            subprocess.run(["clang++", "-std=c++17", "-O2", "-ffreestanding", "-fno-builtin", "-c",
                            str(work / "insw.cpp"), "-o", str(work / "insw.o")], check=True)
            code = subprocess.check_output(["objdump", "-d", str(work / "insw.o")], text=True)
            self.assertIn("cld", code)
            self.assertRegex(code, r"rep\s+insw")

    def test_production_transport(self):
        with tempfile.TemporaryDirectory(prefix="xj380-ide-atapi-") as temporary:
            work = Path(temporary)
            (work / "ide").mkdir()
            (work / "device.h").write_text("#pragma once\n#include <cstddef>\n#include <cstdint>\n")
            header = (ROOT / "OpenXJ380/include/ide/ide.h").read_bytes()
            self.assertEqual(header.decode().replace("\r\n", "\n"), (ROOT / "include/ide/ide.h").read_text())
            (work / "ide/ide.h").write_bytes(header)
            source = (ROOT / "OpenXJ380/driver/ide/ide.cpp").read_text()
            helpers = source[source.index("static bool ide_wait_not_busy("):source.index("// 检测 IDE 设备")]
            for name in ("int ide_detect_device(", "int ide_read(", "int ide_write(", "static int ide_flush("):
                helpers += function(source, name)
            (work / "ide_production.inc").write_text(helpers)
            binary = work / "ide-atapi"
            subprocess.run(["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-g", "-O1",
                            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-I", str(work),
                            str(ROOT / "tests/ide_atapi_harness.cpp"), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=20,
                           env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0:abort_on_error=1",
                                "UBSAN_OPTIONS": "halt_on_error=1"})


if __name__ == "__main__":
    unittest.main()
