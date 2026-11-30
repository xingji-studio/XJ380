# SPDX-License-Identifier: Apache-2.0
"""Read back a real dual-FAT USB image and its existing boot binding format."""
import importlib.util
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
import uuid

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('portable_usb', ROOT / 'tools/make_usb_image.py')
usb = importlib.util.module_from_spec(spec)
spec.loader.exec_module(usb)


class UsbImageTests(unittest.TestCase):
    def test_dual_fat_binding_data_and_one_efi_entry(self):
        for tool in ('sgdisk', 'mkfs.vfat', 'mcopy', 'mmd', 'mdel', 'mlabel', 'mtype'):
            if not shutil.which(tool):
                self.skipTest(tool + ' is required')
        with tempfile.TemporaryDirectory(prefix='xj380-usb-image-') as folder:
            work = Path(folder)
            root = work / 'stage'
            files = {'EFI/BOOT/BOOTX64.EFI': b'MZ USB EFI fixture',
                     'system/kernel.krl': b'\x7fELF USB kernel fixture', 'system/activept.cfk': b'',
                     'system/boot/keep.txt': b'existing boot resources',
                     'config/README.md': b'XJ380 configuration',
                     'var/log/xj380/serial-current.log': b'gpu desktop: fixture\n'}
            for name, data in files.items():
                target = root / name
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data)
            image = work / 'portable USB.img'
            usb.build(root, image, None, 64, 32)
            self.assertLess(image.stat().st_size, 256 * usb.images.MIB)
            disk, (system, esp) = usb.gpt(image)
            self.assertEqual(system['type'], uuid.UUID('ebd0a0a2-b9e5-4433-87c0-68b6b72699c7'))
            self.assertEqual(esp['type'], usb.images.ESP_TYPE_GUID)
            self.assertLess(system['last'], esp['first'])
            def read(partition, name):
                return subprocess.check_output(['mtype', '-i', str(image) + '@@' + str(partition['first'] * 512),
                                                '::/' + name], stderr=subprocess.DEVNULL)
            for name in ('system/kernel.krl', 'var/log/xj380/serial-current.log'):
                self.assertEqual(read(system, name), files[name])
            self.assertEqual(read(system, 'system/boot/BOOTX64.EFI'), files['EFI/BOOT/BOOTX64.EFI'])
            self.assertEqual(read(esp, 'EFI/BOOT/BOOTX64.EFI'), files['EFI/BOOT/BOOTX64.EFI'])
            with self.assertRaises(subprocess.CalledProcessError):
                read(system, 'EFI/BOOT/BOOTX64.EFI')
            binding = usb.images.parse_root_binding(read(esp, 'EFI/XJ380/root.bin'))
            self.assertEqual(binding['filesystem'], 'fat32')
            self.assertEqual((binding['disk_guid'], binding['root_guid'], binding['esp_guid']),
                             (disk, system['guid'], esp['guid']))
            with image.open('rb') as stream:
                stream.seek(system['first'] * 512 + 67)
                serial, = struct.unpack('<I', stream.read(4))
                stream.seek(system['first'] * 512)
                boot = stream.read(512)
                stream.seek(system['first'] * 512 + 512)
                info = stream.read(512)
            free_clusters, = struct.unpack_from('<I', info, 488)
            self.assertNotEqual(free_clusters, 0xffffffff)
            self.assertGreaterEqual(free_clusters * boot[13] * 512, 32 * usb.images.MIB)
            self.assertEqual(binding['volume_id'], serial)
            self.assertEqual(binding['kernel_size'], len(files['system/kernel.krl']))
            self.assertEqual(binding['kernel_crc32c'], usb.images.crc32c(files['system/kernel.krl']))
            for name, data in files.items():
                self.assertEqual((root / name).read_bytes(), data)

    def test_failure_preserves_output_and_rejects_symlink(self):
        with tempfile.TemporaryDirectory(prefix='xj380-usb-image-error-') as folder:
            work = Path(folder)
            stage = work / 'stage'
            stage.mkdir()
            output = work / 'previous.img'
            output.write_bytes(b'previous image')
            with self.assertRaises(ValueError):
                usb.build(stage, output, 256, 64)
            self.assertEqual(output.read_bytes(), b'previous image')
            alias = work / 'alias.img'
            alias.symlink_to(output)
            with self.assertRaises(ValueError):
                usb.build(stage, alias, 256, 64)
            self.assertEqual(output.read_bytes(), b'previous image')


if __name__ == '__main__':
    unittest.main()
