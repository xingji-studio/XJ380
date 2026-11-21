# SPDX-License-Identifier: Apache-2.0
"""Keep the upstream server intact and keep instance data out of installation."""
import hashlib
from pathlib import Path
import tempfile
import unittest

from tools import minecraft_runtime as minecraft


class MinecraftRuntimeTests(unittest.TestCase):
    def fixture(self, work):
        lock = minecraft.load_lock()
        data = b"unchanged upstream server fixture"
        lock.update(size=len(data), sha1=hashlib.sha1(data).hexdigest(), sha256=hashlib.sha256(data).hexdigest())
        (work / lock["archive"]).write_bytes(data)
        return lock, data

    def test_failed_identity_does_not_replace_installed_server(self):
        for field in ("size", "sha1", "sha256"):
            with self.subTest(field=field), tempfile.TemporaryDirectory() as temporary:
                work = Path(temporary)
                lock, _ = self.fixture(work)
                installed = work / "root" / lock["home"] / "server.jar"
                installed.parent.mkdir(parents=True)
                installed.write_bytes(b"previous installed server")
                lock[field] = lock[field] + 1 if field == "size" else "0" * len(lock[field])
                with self.assertRaises(ValueError):
                    minecraft.stage(work / "root", work, lock)
                self.assertEqual(installed.read_bytes(), b"previous installed server")

    def test_stage_preserves_server_and_does_not_accept_terms_or_create_world(self):
        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary)
            lock, data = self.fixture(work)
            root = work / "root"
            minecraft.stage(root, work, lock)
            minecraft.stage(root, work, lock)
            self.assertEqual((root / lock["home"] / "server.jar").read_bytes(), data)
            self.assertEqual((root / "usr/bin/minecraft17").stat().st_mode & 0o777, 0o755)
            self.assertFalse(list(root.rglob("eula.txt")) + list(root.rglob("server.properties")))
            self.assertFalse(list(root.rglob("world")))
            self.assertTrue(minecraft.validate(root, lock)["unchanged_server"])

    def test_verifier_rejects_modified_installed_jar(self):
        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary)
            lock, data = self.fixture(work)
            root = work / "root"
            minecraft.stage(root, work, lock)
            (root / lock["home"] / "server.jar").write_bytes(b"X" + data[1:])
            with self.assertRaisesRegex(ValueError, "checksum"):
                minecraft.validate(root, lock)


if __name__ == "__main__":
    unittest.main()
