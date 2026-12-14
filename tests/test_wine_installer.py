# SPDX-License-Identifier: Apache-2.0
"""Exercise Wine ISO admission with tiny synthetic PAK records, without building an ISO."""
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

from tools import wine_installer as wine

ROOT = Path(__file__).resolve().parents[1]
pak = wine.index.encoder


def desktop():
    records = {path: pak.Entry(path, pak.REGULAR, b"data", 0o755 if path in wine.COMMANDS else 0o644)
               for path in wine.COMMANDS + wine.FILES}
    records.update({path: pak.Entry(path, pak.SYMLINK, target, 0o777) for path, target in wine.LINKS.items()})
    for path in list(records):
        while path != b"/":
            path = path.rsplit(b"/", 1)[0] or b"/"
            records.setdefault(path, pak.Entry(path, pak.DIRECTORY, mode=0o755))
    return records


class WineInstallerTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory(prefix="xj380-wine-preflight-")
        self.addCleanup(work.cleanup)
        self.work = Path(work.name)
        self.boot = self.work / "boot"
        (self.boot / "EFI/XJ380").mkdir(parents=True)
        self.efi = self.boot / "EFI/XJ380/BOOTX64.EFI"
        self.kernel = self.boot / "EFI/XJ380/kernel.krl"
        self.efi.write_bytes(b"MZ" + bytes(126))
        self.kernel.write_bytes(b"\x7fELF" + bytes(252))
        self.root = self.work / "root.pak"
        self.root.write_bytes(pak.LEGACY_MAGIC + bytes(8))
        self.payload = self.work / "system.pak"
        self.stage = self.work / "stage"
        self.stage.mkdir()
        (self.stage / "sentinel").write_bytes(b"existing stage")
        self.normal = self.work / "XJ380-installer.iso"
        self.output = self.work / "XJ380-installer-wine.iso"
        self.normal.write_bytes(b"normal")
        self.output.write_bytes(b"wine")

    def reject(self, message, *, output="", mode="1", boot=True):
        command = ["sh", ROOT / "tools/make_installer_iso.sh", self.stage, self.efi, self.kernel,
                   self.root, self.payload]
        if boot:
            command.append(self.boot)
        env = dict(os.environ, WINE_INSTALLER=mode, INSTALLER_ISO_OUTPUT=str(output), TMPDIR=str(self.work))
        result = subprocess.run(command, cwd=self.work, capture_output=True, text=True, env=env, timeout=15)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(message, result.stderr)
        self.assertEqual((self.stage / "sentinel").read_bytes(), b"existing stage")
        self.assertEqual(self.normal.read_bytes(), b"normal")
        self.assertEqual(self.output.read_bytes(), b"wine")
        self.assertFalse(list(self.work.glob("tmp.*")))

    def test_wine_preflight_yields_normal_ext4_file_index(self):
        records = desktop()
        canonical = b"/apps/Windows/Notepad.exe"
        alias = wine.PE + b"notepad.exe"
        records[alias] = pak.Entry(alias, pak.HARDLINK, mode=0, link=canonical)
        records[b"/lib"] = pak.Entry(b"/lib", pak.DIRECTORY, mode=0o755)
        self.payload.write_bytes(pak.encode(records.values()))
        metadata = self.work / "metadata"
        wine.prepare(self.payload, self.boot, self.output, self.stage, metadata)
        crc = wine.index.CRC()
        self.addCleanup(crc.close)
        plain = self.work / "plain"
        wine.index.prepare(self.payload, plain, crc)
        self.assertEqual(metadata.read_bytes(), plain.read_bytes())
        files = self.work / "files"
        wine.index.files(metadata, self.payload, files, crc, self.boot)
        self.assertEqual(struct.unpack_from("<8sI", files.read_bytes()), (wine.index.MAGIC, 3))

    def test_damaged_or_test_only_desktop_is_refused_before_replacing_stage(self):
        for path, replacement, error in (
            (b"/usr/bin/xj380-wine", None, "missing Wine desktop file"),
            (b"/usr/lib/libXrender.so.1", None, "missing Wine desktop file"),
            (b"/usr/bin/Xwayland", (pak.REGULAR, b"data"), "non-executable"),
            (b"/usr/bin/wine64", (pak.SYMLINK, b"wrong"), "command symlink"),
            (b"/apps/Windows/Notepad.exe", (pak.REGULAR, b"fake"), "does not match"),
            (b"/apps/wine-tests/hello.exe", (pak.REGULAR, b"probe"), "unexpected Wine system entry"),
        ):
            with self.subTest(path=path):
                records = desktop()
                if replacement:
                    records[path] = pak.Entry(path, *replacement)
                else:
                    del records[path]
                self.payload.write_bytes(pak.encode(records.values()))
                self.reject(error)

    def test_profile_and_output_must_be_explicitly_separate(self):
        self.payload.write_bytes(self.root.read_bytes())
        self.reject("must be 0 or 1", mode="yes")
        self.reject("requires independent boot files", boot=False)
        self.reject("single ext4 PAK2")
        alias = self.work / "alias.iso"
        os.link(self.normal, alias)
        link = self.work / "link.iso"
        link.symlink_to(self.normal)
        for path in (self.normal, alias, link):
            self.reject("choose a separate Wine installer ISO", output=path)
        self.reject("inside the ISO staging tree", output=self.stage / "wine.iso")

    def test_boot_files_count_towards_stream_budget(self):
        with self.payload.open("wb") as stream:
            stream.write(pak.MAGIC)
            stream.truncate((4 << 30) - 1)
        self.reject("logical source stream exceeds 4 GiB")


if __name__ == "__main__":
    unittest.main()
