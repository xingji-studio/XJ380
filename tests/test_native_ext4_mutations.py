# SPDX-License-Identifier: Apache-2.0
"""Real-format allocator/truncate tests and exhaustive durable I/O cut checks."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CORE = ROOT / "OpenXJ380/driver/fs/ext4"


def run(*args, **options):
    result = subprocess.run(list(map(str, args)), capture_output=True, **options)
    if result.returncode:
        raise AssertionError(f"{args}: {result.stdout!r}\n{result.stderr.decode(errors='replace')}")
    return result


class NativeExt4MutationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        for name in ("clang++", "mke2fs", "e2fsck", "debugfs"):
            if not shutil.which(name):
                raise unittest.SkipTest(name + " is required")
        cls.temporary = tempfile.TemporaryDirectory(prefix="xj380-mutations-")
        cls.work = Path(cls.temporary.name)
        cls.harness = cls.work / "mutations"
        run("clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", CORE / "native.cpp",
            CORE / "journal.cpp", CORE / "write.cpp", CORE / "directory_index.cpp", CORE / "directory_hash.cpp", CORE / "mapping.cpp", CORE / "orphan.cpp", CORE / "xattr.cpp", CORE / "attributes.cpp", CORE / "namespace.cpp", ROOT / "tests/native_ext4_mutations_harness.cpp",
            "-o", cls.harness)
        cls.environment = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=1",
                               UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1")
        cls.root = cls.work / "root"
        cls.root.mkdir()
        (cls.root / "target").write_bytes(bytes((i * 73 + 11) % 256 for i in range(12000)))
        (cls.root / "filler").write_bytes(b"")

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def fixture(self, block, name, megabytes=16, *, mkfs_options=()):
        image = self.work / f"{name}-{block}.img"
        with image.open("wb") as output:
            output.truncate(megabytes * 1024 * 1024)
        run("mke2fs", "-q", "-F", "-t", "ext4", "-b", block, "-I", "256", "-O", "^orphan_file",
            "-E", "lazy_itable_init=0,lazy_journal_init=0", "-d", self.root, *mkfs_options, image)
        return image

    def test_growth_sparse_holes_and_truncate_do_not_disclose_old_bytes(self):
        for block in (1024, 2048, 4096):
            for operation in ("grow", "shrink"):
                with self.subTest(block=block, operation=operation):
                    image = self.fixture(block, "normal" + operation)
                    output = self.work / "normal-result.img"
                    result = run(self.harness, "normal", operation, image, output,
                                 env=self.environment, timeout=90)
                    self.assertIn(b"persistence passed", result.stdout)

    def test_every_growth_and_truncate_io_cut_recovers_with_linux_fsck(self):
        for block in (1024, 2048, 4096):
            for operation in ("grow", "shrink"):
                with self.subTest(block=block, operation=operation):
                    image = self.fixture(block, "cuts" + operation)
                    result = run(self.harness, "cuts", operation, image, self.work / "cut-result.img",
                                 env=self.environment, timeout=180)
                    self.assertIn(b"four persistence models passed fsck", result.stdout)

    def test_torn_superblock_group_descriptor_and_inode_checkpoint_recover(self):
        for block in (1024, 2048, 4096):
            with self.subTest(block=block):
                image = self.fixture(block, "torn")
                result = run(self.harness, "torn", "grow", image, self.work / "torn-result.img",
                             env=self.environment, timeout=60)
                self.assertIn(b"checkpoints recovered", result.stdout)

    def test_uninitialized_block_group_bitmap_is_initialized_in_the_transaction(self):
        # Automatic journal placement can consume group 1 and initialize its
        # bitmap. Keep a bounded inode table and the journal inside group 0 so
        # the lazy-bitmap precondition does not depend on host mkfs defaults.
        image = self.fixture(1024, "lazy-group", megabytes=24,
                             mkfs_options=("-N", "1024", "-J", "size=1,location=4096"))
        raw = image.read_bytes()
        block = 1024
        gdt = 2 * block
        descriptor_size = int.from_bytes(raw[1024 + 0xfe:1024 + 0x100], "little")
        free = int.from_bytes(raw[gdt + 0xc:gdt + 0xe], "little")
        self.assertGreater(free, 0)
        self.assertTrue(int.from_bytes(raw[gdt + descriptor_size + 0x12:gdt + descriptor_size + 0x14], "little") & 2)
        run("debugfs", "-w", "-R", f"fallocate /filler 0 {free - 1}", image)
        raw = image.read_bytes()
        self.assertEqual(int.from_bytes(raw[gdt + 0xc:gdt + 0xe], "little"), 0)
        self.assertTrue(int.from_bytes(raw[gdt + descriptor_size + 0x12:gdt + descriptor_size + 0x14], "little") & 2)
        run("e2fsck", "-fn", image)
        result = run(self.harness, "normal", "grow", image, self.work / "initialized-group.img",
                     env=self.environment, timeout=60)
        self.assertIn(b"persistence passed", result.stdout)
        result = run(self.harness, "cuts", "grow", image, self.work / "lazy-cut-result.img",
                     env=self.environment, timeout=180)
        self.assertIn(b"four persistence models passed fsck", result.stdout)
        raw = (self.work / "initialized-group.img").read_bytes()
        self.assertFalse(int.from_bytes(raw[gdt + descriptor_size + 0x12:gdt + descriptor_size + 0x14], "little") & 2)

    def test_enospc_abandons_prepared_transaction_without_device_writes(self):
        image = self.fixture(4096, "full")
        info = run("debugfs", "-R", "stats", image).stdout.decode()
        free = int(next(line.split(":", 1)[1] for line in info.splitlines() if line.startswith("Free blocks:")))
        run("debugfs", "-w", "-R", f"fallocate /filler 0 {free - 1}", image)
        run("e2fsck", "-fn", image)
        result = run(self.harness, "enospc", "grow", image, self.work / "full-result.img",
                     env=self.environment, timeout=60)
        self.assertIn(b"zero device writes", result.stdout)


if __name__ == "__main__":
    unittest.main()
