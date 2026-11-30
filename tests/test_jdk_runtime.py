"""Check pinned JDK archive boundaries and the deliberately narrow mmap adapter."""
import hashlib
import io
import json
from pathlib import Path
import subprocess
import tarfile
import tempfile
import unittest

from tools import jdk_runtime

ROOT = Path(__file__).resolve().parents[1]


class JdkRuntimeTests(unittest.TestCase):
    def archive(self, directory, members, *, modes=None):
        archive = directory / "jdk.tar.gz"
        with tarfile.open(archive, "w:gz") as package:
            for name, data in members:
                entry = tarfile.TarInfo(name)
                if isinstance(data, tuple):
                    entry.type = tarfile.SYMTYPE
                    entry.linkname = data[0]
                    package.addfile(entry)
                else:
                    entry.size = len(data)
                    entry.mode = (modes or {}).get(name, 0o755 if name.endswith("/java") else 0o644)
                    package.addfile(entry, io.BytesIO(data))
        lock = {"schema": 1, "architecture": "x86_64", "home": "usr/lib/jvm/jdk-17",
                "archive": archive.name, "sha256": hashlib.sha256(archive.read_bytes()).hexdigest()}
        return lock

    def test_hash_mismatch_cannot_replace_existing_runtime(self):
        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary)
            lock = self.archive(work, [("jdk/bin/java", b"new")])
            lock["sha256"] = "0" * 64
            target = work / "root/usr/lib/jvm/jdk-17/bin/java"
            target.parent.mkdir(parents=True)
            target.write_bytes(b"existing")
            with self.assertRaisesRegex(ValueError, "missing or damaged"):
                jdk_runtime.stage(work / "root", work, lock, with_profile=False)
            self.assertEqual(target.read_bytes(), b"existing")

    def test_safe_links_and_manifest_detect_changed_content(self):
        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary)
            lock = self.archive(work, [("jdk/bin/java", b"binary"), ("jdk/legal/license", b"notice"),
                                       ("jdk/legal/alias", ("license",))])
            root = work / "root"
            jdk_runtime.stage(root, work, lock, with_profile=False)
            target = root / lock["home"] / "bin/java"
            self.assertEqual(target.stat().st_mode & 0o777, 0o755)
            self.assertEqual((root / lock["home"] / "legal/alias").read_bytes(), b"notice")
            manifest = json.loads((root / jdk_runtime.MANIFEST).read_text())
            self.assertEqual(manifest["runtime"], lock)
            target.write_bytes(b"damaged")
            with self.assertRaisesRegex(ValueError, "JDK content mismatch"):
                jdk_runtime.validate(root, lock)

    def test_archive_and_symlink_paths_cannot_escape_jdk(self):
        for name, value in (("jdk/../../outside", b"bad"), ("/outside", b"bad"),
                            ("jdk/legal/alias", ("../../../../../../outside",)),
                            ("jdk/legal/alias", ("/outside",))):
            with self.subTest(name=name, value=value), tempfile.TemporaryDirectory() as temporary:
                work = Path(temporary)
                lock = self.archive(work, [(name, value)])
                with self.assertRaises(ValueError):
                    jdk_runtime.stage(work / "root", work, lock, with_profile=False)
                self.assertFalse((work / "outside").exists())

    def test_restage_preserves_read_only_upstream_notices(self):
        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary)
            lock = self.archive(work, [("jdk/legal/notice.md", b"upstream notice")],
                                modes={"jdk/legal/notice.md": 0o444})
            root = work / "root"
            jdk_runtime.stage(root, work, lock, with_profile=False)
            jdk_runtime.stage(root, work, lock, with_profile=False)
            notice = root / lock["home"] / "legal/notice.md"
            self.assertEqual(notice.read_bytes(), b"upstream notice")
            self.assertEqual(notice.stat().st_mode & 0o777, 0o444)

    def test_adapter_only_changes_the_read_only_module_image(self):
        with tempfile.TemporaryDirectory(prefix="xj380-jdk-adapter-") as temporary:
            executable = Path(temporary) / "adapter"
            subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                            str(ROOT / "tests/jdk_compat_harness.c"), "-o", str(executable)], check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    unittest.main()
