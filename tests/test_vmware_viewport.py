"""Exercise only the offline VMX hint editor, without starting Workstation."""
from pathlib import Path
import tempfile
import unittest

from tools.vmware_viewport import update_viewport


class ViewportTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.vmx = Path(folder.name) / "XJ380.vmx"
        self.original = ('.encoding = "GBK"\r\ndisplayName = "虚拟机"\r\n'
                         'nvme0:0.fileName = "XJ380.vmdk"\r\nsvga.vramSize = "268435456"\r\n').encode("gbk")
        self.vmx.write_bytes(self.original)

    def test_update_preserves_vm_specific_settings_and_encoding(self):
        self.vmx.write_bytes(self.original + b'Guestinfo.XJ380.viewport = "800x600"\r\n')
        update_viewport(self.vmx, (1718, 918))
        expected = self.original + b'guestinfo.xj380.viewport = "1718x918"\r\n'
        self.assertEqual(self.vmx.read_bytes(), expected)
        update_viewport(self.vmx, (1718, 918))
        self.assertEqual(self.vmx.read_bytes(), expected)
        update_viewport(self.vmx, None)
        self.assertEqual(self.vmx.read_bytes(), self.original)

    def test_active_or_suspended_vm_is_untouched(self):
        for name in ("XJ380.vmx.lck", "XJ380.vmdk.lck", "XJ380.vmss"):
            marker = self.vmx.with_name(name)
            marker.touch()
            with self.assertRaises(RuntimeError):
                update_viewport(self.vmx, (1718, 918))
            self.assertEqual(self.vmx.read_bytes(), self.original)
            marker.unlink()
