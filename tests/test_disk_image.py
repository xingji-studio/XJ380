"""Verify real GPT images, filesystem contents, and failure preservation."""
import importlib.util
import os
from pathlib import Path
import shutil
import shlex
import struct
import subprocess
import tempfile
import unittest
from unittest import mock
import uuid
import zlib

ROOT = Path(__file__).resolve().parents[1]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


images = load("disk_image", ROOT / "OpenXJ380/tools/make_disk_image.py")


def gpt_partitions(image):
    with image.open("rb") as stream:
        stream.seek(512)
        header = stream.read(512)
        assert header[:8] == b"EFI PART"
        header_size, checksum = struct.unpack_from("<II", header, 12)
        checked = bytearray(header[:header_size])
        checked[16:20] = b"\0" * 4
        assert zlib.crc32(checked) & 0xffffffff == checksum
        table_lba, count, entry_size, table_checksum = struct.unpack_from("<QIII", header, 72)
        stream.seek(table_lba * 512)
        table = stream.read(count * entry_size)
        assert zlib.crc32(table) & 0xffffffff == table_checksum
        stream.seek(image.stat().st_size - 512)
        backup = stream.read(512)
        assert backup[:8] == b"EFI PART"
        backup_size, backup_checksum = struct.unpack_from("<II", backup, 12)
        checked = bytearray(backup[:backup_size])
        checked[16:20] = b"\0" * 4
        assert zlib.crc32(checked) & 0xffffffff == backup_checksum
    partitions = []
    for offset in range(0, len(table), entry_size):
        entry = table[offset:offset + entry_size]
        if not any(entry[:16]):
            continue
        first, last = struct.unpack_from("<QQ", entry, 32)
        partitions.append((str(uuid.UUID(bytes_le=entry[:16])), first, last,
                           entry[56:128].decode("utf-16le").rstrip("\0")))
    return partitions


class StagedUsageTests(unittest.TestCase):
    def test_logical_sparse_sizes_and_filesystem_link_semantics(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            payload = root / "payload"
            images.create_file(payload, 60 * images.MIB)
            os.link(payload, root / "hard-link")
            (root / "symbolic-link").symlink_to("payload")
            self.assertEqual(images.staged_usage(root, "fat32").content_bytes, 180 * images.MIB)
            self.assertEqual(images.staged_usage(root, "ext4").content_bytes, 60 * images.MIB + len("payload"))

    def test_directory_symlinks_are_preserved_by_ext4_and_fat_cycles_fail(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "cycle").symlink_to(".", target_is_directory=True)
            self.assertEqual(images.staged_usage(root, "ext4").content_bytes, 1)
            with self.assertRaisesRegex(ValueError, "directory link cycle"):
                images.staged_usage(root, "fat32")

    def test_fat32_rejects_a_single_file_above_its_size_limit(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            images.create_file(root / "too-large", 1 << 32)
            with self.assertRaisesRegex(ValueError, "FAT32 4 GiB limit"):
                images.staged_usage(root, "fat32")


class DiskImageTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        for command in ("sgdisk", "mkfs.vfat", "mcopy", "mke2fs", "e2fsck", "debugfs"):
            if not shutil.which(command):
                raise unittest.SkipTest(f"{command} is needed for disk-image integration tests")

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="xj380-disk-image-")
        self.addCleanup(self.temporary.cleanup)
        self.work = Path(self.temporary.name)
        self.root = self.work / "staged root"
        self.content = {
            "EFI/BOOT/BOOTX64.EFI": b"MZ EFI fixture",
            "system/kernel.krl": b"\x7fELF kernel fixture",
            "system/activept.cfk": b"",
            "config/README.md": b"native configuration guide\n",
            "config/example/settings.json": b'{"enabled":true}\n',
            "apps/private/application.elf": b"\x7fELF application fixture",
            "users/test/中文设置.json": "用户配置\n".encode(),
        }
        for name, data in self.content.items():
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        self.image = self.work / "my OS.img"

    def fat_file(self, image, start, name):
        destination = self.work / "readback"
        subprocess.run(["mcopy", "-o", "-i", f"{image}@@{start * 512}", f"::/{name}", str(destination)],
                       check=True, capture_output=True)
        return destination.read_bytes()

    def test_ext4_root_and_minimal_fat32_esp(self):
        images.build_image(self.root, self.image, filesystem="ext4", size_mib=128)
        self.assertEqual(self.image.stat().st_size, 128 * images.MIB)
        partitions = gpt_partitions(self.image)
        self.assertEqual(len(partitions), 2)
        root, esp = partitions
        self.assertEqual(root[0], "0fc63daf-8483-4772-8e79-3d69d8477de4")
        self.assertEqual(esp[0], "c12a7328-f81f-11d2-ba4b-00a0c93ec93b")
        self.assertEqual((root[3], esp[3]), ("XJ380", "ESP"))
        self.assertLess(root[2], esp[1])
        self.assertLess(esp[2], 128 * 2048 - 33)
        root_image = self.work / "root.img"
        with self.image.open("rb") as source:
            source.seek(root[1] * 512)
            root_image.write_bytes(source.read((root[2] - root[1] + 1) * 512))
        subprocess.run(["e2fsck", "-fn", str(root_image)], check=True, capture_output=True)
        with root_image.open("rb") as stream:
            stream.seek(1024)
            superblock = stream.read(1024)
        self.assertEqual(superblock[56:58], b"\x53\xef")
        compatible, incompatible, readonly = struct.unpack_from("<III", superblock, 92)
        self.assertFalse(compatible & (0x400 | 0x1000))  # fast_commit / orphan_file
        self.assertFalse(incompatible & ~0x2d2)        # supported on-disk layout
        self.assertFalse(readonly & ~0x47b)           # supported read/write features
        for name, expected in self.content.items():
            output = subprocess.run(["debugfs", "-R", f'cat "{name}"', str(root_image)],
                                    check=True, capture_output=True)
            self.assertEqual(output.stdout, expected, name)
        for name in images.ESP_BOOT_FILES:
            self.assertEqual(self.fat_file(self.image, esp[1], name), self.content[name])
        descriptor = self.fat_file(self.image, esp[1], images.ROOT_BINDING_PATH)
        self.assertEqual(images.parse_root_binding(descriptor)["kernel_size"], len(self.content["system/kernel.krl"]))
        missing_marker = subprocess.run(["mcopy", "-i", f"{self.image}@@{esp[1] * 512}",
                                         "::/system/activept.cfk", str(self.work / "no-marker")], capture_output=True)
        self.assertNotEqual(missing_marker.returncode, 0)
        missing = subprocess.run(["mcopy", "-i", f"{self.image}@@{esp[1] * 512}",
                                  "::/config/README.md", str(self.work / "must-not-exist")], capture_output=True)
        self.assertNotEqual(missing.returncode, 0)

    def test_default_fat32_contains_the_complete_staged_root(self):
        images.build_image(self.root, self.image, size_mib=128)
        partitions = gpt_partitions(self.image)
        self.assertEqual(len(partitions), 1)
        self.assertEqual(partitions[0][0], "c12a7328-f81f-11d2-ba4b-00a0c93ec93b")
        for name in ("config/README.md", "apps/private/application.elf", "system/kernel.krl"):
            self.assertEqual(self.fat_file(self.image, partitions[0][1], name), self.content[name])
        self.assertEqual(self.image.stat().st_size, 128 * images.MIB)

    def test_explicit_fat_size_keeps_the_backup_gpt_intact(self):
        images.build_image(self.root, self.image, size_mib=128, fat_mib=64)
        partition = gpt_partitions(self.image)[0]
        self.assertEqual((partition[2] - partition[1] + 1) * 512, 64 * images.MIB)
        self.assertEqual(self.image.stat().st_size, 128 * images.MIB)

    def test_explicit_partition_sizes_are_kept_with_automatic_total_capacity(self):
        for filesystem, options, expected_size, expected_partition in (
                ("fat32", {"fat_mib": 80}, 82, 80), ("ext4", {"esp_mib": 96}, 130, 96)):
            with self.subTest(filesystem=filesystem):
                images.build_image(self.root, self.image, filesystem=filesystem, **options)
                partition = gpt_partitions(self.image)[-1]
                self.assertEqual((partition[2] - partition[1] + 1) * 512, expected_partition * images.MIB)
                self.assertEqual(self.image.stat().st_size, expected_size * images.MIB)

    def test_automatic_images_reserve_twenty_percent_and_shrink_after_removal(self):
        for filesystem in ("fat32", "ext4"):
            with self.subTest(filesystem=filesystem):
                payload = self.root / "apps/private/large.dat"
                with payload.open("wb") as stream:
                    for _ in range(60):
                        stream.write(b"x" * images.MIB)
                    stream.write(b"end")
                    stream.seek(0)
                    stream.write(b"begin")
                content_bytes = sum(len(data) for data in self.content.values()) + payload.stat().st_size
                images.build_image(self.root, self.image, filesystem=filesystem)
                large_size = self.image.stat().st_size
                self.assertEqual(large_size % images.MIB, 0)
                self.assertGreaterEqual(large_size, (content_bytes * 6 + 4) // 5 + 2 * images.MIB)
                self.assertLess(large_size, 256 * images.MIB)
                partitions = gpt_partitions(self.image)
                target = self.work / "payload-readback"
                with self.image.open("rb") as stream:
                    stream.seek(partitions[0][1] * 512 + (0 if filesystem == "fat32" else 1024))
                    metadata = stream.read(512 if filesystem == "fat32" else 1024)
                    if filesystem == "fat32":
                        unit = metadata[13] * 512
                        reserved = struct.unpack_from("<H", metadata, 14)[0]
                        fat_sectors = struct.unpack_from("<I", metadata, 36)[0]
                        sectors = struct.unpack_from("<I", metadata, 32)[0]
                        clusters = (sectors - reserved - metadata[16] * fat_sectors) // metadata[13]
                        stream.seek((partitions[0][1] + reserved) * 512)
                        table = stream.read((clusters + 2) * 4)
                        free = sum((struct.unpack_from("<I", table, index * 4)[0] & 0x0fffffff) == 0
                                   for index in range(2, clusters + 2)) * unit
                    else:
                        free = (struct.unpack_from("<I", metadata, 12)[0] -
                                struct.unpack_from("<I", metadata, 8)[0]) * 4096
                self.assertGreaterEqual(free, (content_bytes + 4) // 5)
                if filesystem == "fat32":
                    subprocess.run(["mcopy", "-o", "-i", f"{self.image}@@{partitions[0][1] * 512}",
                                    "::/apps/private/large.dat", str(target)], check=True, capture_output=True)
                else:
                    partition = self.work / "root-readback.img"
                    with self.image.open("rb") as incoming, partition.open("wb") as outgoing:
                        incoming.seek(partitions[0][1] * 512)
                        outgoing.write(incoming.read((partitions[0][2] - partitions[0][1] + 1) * 512))
                    subprocess.run(["debugfs", "-R", f'dump /apps/private/large.dat "{target}"', str(partition)],
                                   check=True, capture_output=True)
                self.assertEqual(target.stat().st_size, payload.stat().st_size)
                with target.open("rb") as stream:
                    self.assertEqual(stream.read(5), b"begin")
                    stream.seek(-3, os.SEEK_END)
                    self.assertEqual(stream.read(), b"end")
                payload.unlink()
                images.build_image(self.root, self.image, filesystem=filesystem)
                self.assertLess(self.image.stat().st_size, large_size)
                self.assertEqual(self.image.stat().st_size, (66 if filesystem == "fat32" else 98) * images.MIB)

    def test_auto_ext4_has_space_and_inodes_for_many_small_files(self):
        for group in range(100):
            directory = self.root / f"tiny/{group}"
            directory.mkdir(parents=True)
            for index in range(100):
                (directory / f"长文件名-{index}.txt").write_bytes(b"x")
        images.build_image(self.root, self.image, filesystem="ext4")
        self.assertLess(self.image.stat().st_size, 160 * images.MIB)
        root_partition = gpt_partitions(self.image)[0]
        partition = self.work / "many-small-files.img"
        with self.image.open("rb") as incoming, partition.open("wb") as outgoing:
            incoming.seek(root_partition[1] * 512)
            outgoing.write(incoming.read((root_partition[2] - root_partition[1] + 1) * 512))
        subprocess.run(["e2fsck", "-fn", str(partition)], check=True, capture_output=True)
        result = subprocess.run(["debugfs", "-R", 'cat "tiny/99/长文件名-99.txt"', str(partition)],
                                check=True, capture_output=True)
        self.assertEqual(result.stdout, b"x")

    def test_auto_images_preserve_the_counted_link_contents(self):
        shared = self.root / "apps/private/shared.dat"
        shared.write_bytes(b"linked contents\n")
        os.link(shared, self.root / "apps/private/hard-link.dat")
        (self.root / "apps/private/symbolic-link.dat").symlink_to("shared.dat")
        for filesystem in ("fat32", "ext4"):
            with self.subTest(filesystem=filesystem):
                images.build_image(self.root, self.image, filesystem=filesystem)
                part = gpt_partitions(self.image)[0]
                if filesystem == "fat32":
                    for name in ("shared.dat", "hard-link.dat", "symbolic-link.dat"):
                        self.assertEqual(self.fat_file(self.image, part[1], f"apps/private/{name}"),
                                         shared.read_bytes())
                else:
                    partition = self.work / "links.img"
                    with self.image.open("rb") as incoming, partition.open("wb") as outgoing:
                        incoming.seek(part[1] * 512)
                        outgoing.write(incoming.read((part[2] - part[1] + 1) * 512))
                    stats = []
                    for name in ("shared.dat", "hard-link.dat", "symbolic-link.dat"):
                        result = subprocess.run(["debugfs", "-R", f"stat apps/private/{name}", str(partition)],
                                                check=True, capture_output=True)
                        stats.append(result.stdout)
                    self.assertEqual(stats[0].splitlines()[0], stats[1].splitlines()[0])
                    self.assertIn(b'Fast link dest: "shared.dat"', stats[2])

    def test_insufficient_explicit_partitions_preserve_previous_image(self):
        images.create_file(self.root / "apps/private/large.dat", 80 * images.MIB)
        self.image.write_bytes(b"previous working image")
        for options in ({"filesystem": "fat32", "size_mib": 66}, {"fat_mib": 64},
                        {"filesystem": "ext4", "size_mib": 98}):
            with self.subTest(options=options), self.assertRaisesRegex(ValueError, "too small"):
                images.build_image(self.root, self.image, **options)
            self.assertEqual(self.image.read_bytes(), b"previous working image")
            self.assertEqual(list(self.work.glob(".my OS.img-*")), [])

    def test_format_failure_preserves_previous_image(self):
        self.image.write_bytes(b"previous working image")
        execute = images.run

        def fail_format(arguments, sudo=None):
            if arguments[0] == "mke2fs":
                raise subprocess.CalledProcessError(1, arguments)
            return execute(arguments, sudo)

        with mock.patch.object(images, "run", side_effect=fail_format):
            with self.assertRaises(subprocess.CalledProcessError):
                images.build_image(self.root, self.image, filesystem="ext4", size_mib=128)
        self.assertEqual(self.image.read_bytes(), b"previous working image")
        self.assertEqual(list(self.work.glob(".my OS.img-*")), [])

    def test_invalid_sizes_and_missing_boot_files_do_not_replace_image(self):
        self.image.write_bytes(b"previous working image")
        for options in ({"filesystem": "ext4", "size_mib": 64},
                        {"filesystem": "ext4", "size_mib": 128, "esp_mib": 32},
                        {"size_mib": 128, "fat_mib": 128},
                        {"filesystem": "unknown"}):
            with self.subTest(options=options), self.assertRaises(ValueError):
                images.build_image(self.root, self.image, **options)
            self.assertEqual(self.image.read_bytes(), b"previous working image")
        (self.root / "system/kernel.krl").unlink()
        with self.assertRaises(ValueError):
            images.build_image(self.root, self.image, filesystem="ext4", size_mib=128)
        self.assertEqual(self.image.read_bytes(), b"previous working image")


class ImageBuildOptionTests(unittest.TestCase):
    def test_both_wrappers_leave_unset_capacities_to_the_formatter(self):
        for prefix in (ROOT, ROOT / "OpenXJ380"):
            build = load("automatic_staging_" + prefix.name, prefix / "tools/ninja_build.py")
            for complete in (False, True):
                with self.subTest(prefix=prefix, complete=complete), \
                     mock.patch.dict(os.environ, {}, clear=True), \
                     mock.patch.object(build, "stage_full_system"), mock.patch.object(build, "reset_dir"), \
                     mock.patch.object(build, "run") as execute:
                    build.vdisk(complete=complete)
                    command = execute.call_args.args[0]
                    self.assertNotIn("--size-mib", command)
                    self.assertNotIn("--esp-mib", command)

    def test_product_and_provider_forward_filesystem_and_output_options(self):
        for prefix in (ROOT, ROOT / "OpenXJ380"):
            build = load("staging_" + prefix.name, prefix / "tools/ninja_build.py")
            with tempfile.TemporaryDirectory() as directory:
                image = Path(directory) / "output.img"
                explicit_image = Path(directory) / "selected output.img"
                stage = Path(directory) / "stage"
                for filesystem in ("fat32", "ext4"):
                    # Exercise environment selection and explicit override of
                    # the opposite value, including an explicit output path.
                    for explicit in (False, True):
                        environment_fs = ("ext4" if filesystem == "fat32" else "fat32") if explicit else filesystem
                        environment = {"VDISK_FS": environment_fs, "VDISK_IMAGE": str(image),
                                       "VDISK_ROOT": str(stage), "VDISK_SIZE_MIB": "512", "VDISK_ESP_MIB": "96",
                                       "VDISK_FAT_MIB": "384", "VDISK_SUDO": ""}
                        for complete in (False, True):
                            with self.subTest(prefix=prefix, filesystem=filesystem, explicit=explicit, complete=complete), \
                                 mock.patch.dict(os.environ, environment), \
                                 mock.patch.object(build, "stage_full_system") as staging, \
                                 mock.patch.object(build, "reset_dir") as reset, \
                                 mock.patch.object(build, "run") as execute:
                                options = {"filesystem": filesystem, "image_path": explicit_image} if explicit else {}
                                build.vdisk(complete=complete, **options)
                                staging.assert_called_once_with(stage, include_linux_compat=complete,
                                                                filesystem=filesystem)
                                execute.assert_called_once()
                                self.assertEqual(reset.call_args_list,
                                                 [mock.call(stage, explain_fix=True), mock.call(stage, explain_fix=True)])
                                command = execute.call_args.args[0]
                                formatter = Path(command[1])
                                expected_formatter = (build.provider_path("tools", "make_disk_image.py")
                                                      if prefix == ROOT else prefix / "tools/make_disk_image.py")
                                self.assertEqual(formatter, expected_formatter)
                                self.assertTrue(formatter.is_file(), f"selected formatter does not exist: {formatter}")
                                self.assertEqual(command[command.index("--fs") + 1], filesystem)
                                self.assertEqual(command[command.index("--image") + 1],
                                                 str(explicit_image if explicit else image))
                                self.assertEqual(command[command.index("--root") + 1], str(stage))
                                self.assertEqual(command[command.index("--size-mib") + 1], "512")
                                self.assertEqual(command[command.index("--esp-mib") + 1], "96")
                                if filesystem == "fat32":
                                    self.assertEqual(command[command.index("--fat-mib") + 1], "384")
                                else:
                                    self.assertNotIn("--fat-mib", command)

    def test_unknown_filesystem_fails_before_touching_staging_or_output(self):
        for prefix in (ROOT, ROOT / "OpenXJ380"):
            build = load("unknown_filesystem_" + prefix.name, prefix / "tools/ninja_build.py")
            with tempfile.TemporaryDirectory() as directory:
                image = Path(directory) / "existing.img"
                image.write_bytes(b"previous working image")
                stage = Path(directory) / "existing stage"
                stage.mkdir()
                sentinel = stage / "keep.txt"
                sentinel.write_bytes(b"previous staging data")
                for complete in (False, True):
                    for explicit in (False, True):
                        environment = {"VDISK_FS": "fat32" if explicit else "unsupported",
                                       "VDISK_IMAGE": str(image), "VDISK_ROOT": str(stage)}
                        with self.subTest(prefix=prefix, complete=complete, explicit=explicit), \
                             mock.patch.dict(os.environ, environment), \
                             mock.patch.object(build, "stage_full_system") as staging, \
                             mock.patch.object(build, "reset_dir") as reset, \
                             mock.patch.object(build, "run") as execute:
                            options = {"filesystem": "unsupported"} if explicit else {}
                            with self.assertRaisesRegex(SystemExit, "VDISK_FS must be fat32 or ext4"):
                                build.vdisk(complete=complete, **options)
                            staging.assert_not_called()
                            reset.assert_not_called()
                            execute.assert_not_called()
                            self.assertEqual(image.read_bytes(), b"previous working image")
                            self.assertEqual(sentinel.read_bytes(), b"previous staging data")
                            self.assertEqual(sorted(path.name for path in stage.iterdir()), ["keep.txt"])

    def test_product_and_provider_qemu_use_the_selected_image(self):
        for prefix in (ROOT, ROOT / "OpenXJ380"):
            build = load("qemu_staging_" + prefix.name, prefix / "tools/ninja_build.py")
            for usb in ("0", "1"):
                with mock.patch.dict(os.environ, {"VDISK_IMAGE": "out/OS,ext4 image.img", "SUDO": "0",
                                                  "USB_BOOT": usb}), \
                     mock.patch.object(build, "ovmf_firmware", return_value=Path("/tmp/OVMF.fd"), create=True):
                    command = shlex.split(build.qemu_cmd())
                drive = command[command.index("-drive") + 1]
                self.assertIn("file=out/OS,,ext4 image.img,", drive)


if __name__ == "__main__":
    unittest.main()
