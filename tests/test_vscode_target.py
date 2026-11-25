# SPDX-License-Identifier: Apache-2.0
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import ANY, patch

from tools import ninja_build
from tools import vscode_graphics_runtime
from tools import vscode_runtime


class VscodeTargetTests(unittest.TestCase):
    def test_packages_from_cached_inputs_once_and_preserves_existing_image(self):
        with tempfile.TemporaryDirectory(prefix="xj380-vscode-target-") as directory:
            root = Path(directory)
            image = root / "XJ380-vscode.img"
            components = {"kernel.krl": "a" * 64}
            with (patch.dict(os.environ, {"VSCODE_STAGE_PARENT": directory}),
                  patch.object(ninja_build, "vscode_component_hashes", return_value=components) as component_hashes,
                  patch.object(ninja_build, "stage_full_system") as stage_system,
                  patch.object(ninja_build, "build_vscode_disk_image",
                               side_effect=lambda _stage, target: target.write_bytes(b"test-image")),
                  patch.object(vscode_runtime, "verified_archive", return_value=root / "cached.tar.gz") as archive,
                  patch.object(vscode_runtime, "fetch", side_effect=AssertionError("network fetch is forbidden")) as fetch,
                  patch.object(vscode_runtime, "stage", return_value={"files": 1}),
                  patch.object(vscode_runtime, "validate", return_value={"profile": "desktop"}),
                  patch.object(vscode_graphics_runtime, "load_lock", return_value={"schema": 1}),
                  patch.object(vscode_graphics_runtime, "stage", return_value={"files": 1}),
                  patch.object(vscode_graphics_runtime, "validate", return_value={"objects": 1})):
                ninja_build.ensure_vscode_image(image)
                image_bytes = image.read_bytes()
                ninja_build.ensure_vscode_image(image)

                archive.assert_called_once()
                fetch.assert_not_called()
                self.assertEqual(image.read_bytes(), image_bytes)
                metadata_path = ninja_build.vscode_image_metadata_path(image)
                metadata = json.loads(metadata_path.read_text())
                self.assertFalse(metadata["release_image_inclusion"])
                self.assertEqual(metadata["image_type"], "local-vscode-acceptance")

                stage_system.assert_called_once_with(
                    ANY, include_linux_compat=False, filesystem="ext4")
                metadata["image_type"] = "unmanaged"
                metadata_path.write_text(json.dumps(metadata))
                with self.assertRaisesRegex(SystemExit, "not a managed VS Code test image"):
                    ninja_build.ensure_vscode_image(image)
                metadata["image_type"] = "local-vscode-acceptance"
                metadata_path.write_text(json.dumps(metadata))

                component_hashes.return_value = {"kernel.krl": "b" * 64}
                with self.assertRaisesRegex(SystemExit, "predates the current XJ380 build"):
                    ninja_build.ensure_vscode_image(image)
                self.assertEqual(image.read_bytes(), image_bytes)

    def test_qemu_command_disables_all_network_devices(self):
        image = Path("/tmp/vscode-test.img")
        serial = Path("/tmp/vscode-test-serial.log")
        with patch.dict(os.environ, {"VSCODE_ACCEL": "tcg", "VSCODE_DISPLAY": "gtk"}):
            command = ninja_build.vscode_qemu_command(image, serial)

        self.assertIn("-nic", command)
        self.assertEqual(command[command.index("-nic") + 1], "none")
        self.assertNotIn("-netdev", command)
        self.assertNotIn("-device", command[command.index("-nic") + 2:command.index("-drive")])
        self.assertIn("file=/tmp/vscode-test.img", command[command.index("-drive") + 1])
        self.assertEqual(command[command.index("-display") + 1], "gtk")


if __name__ == "__main__":
    unittest.main()
