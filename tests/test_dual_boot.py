# SPDX-License-Identifier: Apache-2.0
"""Host-only tests of the opt-in BIOS/MBR path. No block device access."""
from pathlib import Path
import importlib.util
import os
import struct
import subprocess
import tempfile
import unittest
from unittest import mock
import zlib

ROOT = Path(__file__).resolve().parents[1]


class DualImageTests(unittest.TestCase):
    def setUp(self):
        spec = importlib.util.spec_from_file_location("dual_boot", ROOT / "tools/dual_boot.py")
        self.builder = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.builder)
        work = tempfile.TemporaryDirectory(prefix="xj380-dual-master-")
        self.addCleanup(work.cleanup)
        self.root = self.builder.OUT = Path(work.name)
        self.image = self.root / "test.iso"
        (self.root / "installer").mkdir()
        stage = bytes(range(256)) * 128
        (self.root / "stage.bin").write_bytes(stage)
        code = b"\xeb\x54XJBIOS01" + bytes(430)
        (self.root / "mbr.bin").write_bytes(code)
        raw = bytearray(64 * 2048)
        raw[440:444] = b"ABCD"
        raw[450] = 0xee
        raw[510:520] = b"\x55\xaaEFI PART"
        raw[33 * 2048:49 * 2048] = stage
        self.layout = {"boot/bios.img": (32, 2048 + len(stage))}
        for i, file in enumerate(self.builder.BOOT_FILES):
            name = "installer/" + file
            data = file.encode() * (i + 2)
            (self.root / name).write_bytes(data)
            self.layout[name] = (50 + i, len(data))
            off = (50 + i) * 2048
            raw[off:off + len(data)] = data
        self.original = bytes(raw)
        self.image.write_bytes(raw)

    def master(self):
        with mock.patch.object(self.builder, "layout", return_value=self.layout):
            self.builder.master(self.image, self.root)

    def test_usb_and_optical_point_to_same_stage_and_payload(self):
        self.master()
        data = self.image.read_bytes()
        self.assertEqual(data[440:32 * 2048], self.original[440:32 * 2048])
        self.assertEqual(data[32 * 2048 + 440:], self.original[32 * 2048 + 440:])
        for offset, sector in ((0, 512), (32 * 2048, 2048)):
            header = data[offset:offset + 440]
            self.assertEqual(header[2:10], b"XJBIOS01")
            self.assertEqual(struct.unpack_from("<HQ", header, 10), (sector, 33 * 2048 // sector))
            self.assertEqual(header[20:], data[20:440])
            self.assertNotEqual(header[68:84], bytes(16))
            self.assertEqual(struct.unpack_from("<H", header, 84)[0],
                             sum(struct.unpack_from("<16384H", data, 33 * 2048)) & 65535)
            for i, name in enumerate(self.builder.BOOT_FILES):
                raw = (self.root / "installer" / name).read_bytes()
                self.assertEqual(struct.unpack_from("<III", header, 32 + i * 12), (50 + i, len(raw), zlib.crc32(raw)))

    def test_refuse_existing_boot_code_and_stale_payload(self):
        for offset, message in ((439, "system area"), (50 * 2048, "boot file")):
            with self.subTest(offset=offset):
                raw = bytearray(self.original)
                raw[offset] ^= 1
                self.image.write_bytes(raw)
                with self.assertRaisesRegex(ValueError, message):
                    self.master()
                self.assertEqual(self.image.read_bytes(), raw)


class DualBootTests(unittest.TestCase):
    def test_primary_editor_and_bound_root(self):
        self.run_harness("dual_boot_harness.cpp")

    def test_bios_physical_source_resolver(self):
        self.run_harness("bios_source_harness.cpp")

    def test_bios_nvme_pci_command(self):
        self.run_harness("bios_nvme_harness.cpp")

    def test_boot_code_publication(self):
        self.run_harness("bios_publish_harness.cpp", True)

    @staticmethod
    def run_harness(name, publish=False):
        with tempfile.TemporaryDirectory(prefix="xj380-mbr-") as tmp:
            exe = Path(tmp) / "dual"
            # Only the forward declaration is needed by BlockSourceHardware.
            (Path(tmp) / "pci").mkdir()
            (Path(tmp) / "pci/pci.h").write_text("#pragma once\nstruct pci_device_t;\n")
            blobs = []
            if publish:
                folder = Path(tmp) / "out/dual"
                folder.mkdir(parents=True)
                subprocess.run(["nasm", "-f", "bin", ROOT / "boot/bios/mbr.asm", "-o", folder / "mbr.bin"], check=True)
                (folder / "stage.bin").write_bytes(bytes((x * 23 + 19) % 251 for x in range(32768)))
                for blob in ("mbr", "stage"):
                    obj = folder / (blob + ".o")
                    subprocess.run(["objcopy", "-I", "binary", "-O", "elf64-x86-64", "-B", "i386:x86-64",
                                    f"out/dual/{blob}.bin", obj], cwd=tmp, check=True)
                    blobs.append(obj)
            subprocess.run(["clang++", "-std=c++17", "-DXJ_DUAL_BOOT", "-Wall", "-Wextra", "-Werror", "-g", "-O1",
                            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                            "-I", tmp, "-idirafter", str(ROOT / "OpenXJ380/include"),
                            str(ROOT / "OpenXJ380/kernel/installer/partition_table.cpp"),
                            "-idirafter", str(ROOT / "include"), str(ROOT / "tests" / name), *blobs,
                            "-Wl,-z,noexecstack", "-o", str(exe)], check=True)
            subprocess.run([exe], check=True, timeout=20,
                           env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0:abort_on_error=1",
                                "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1"})


if __name__ == "__main__":
    unittest.main()
