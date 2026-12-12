# SPDX-License-Identifier: Apache-2.0
"""Exercise the two application boundaries without running a downloaded JAR."""
import json
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from tools import hmcl_image


PROFILE = hmcl_image.PROFILE
JVM = "/usr/lib/jvm/jdk-17/bin/java"


class HmclTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.home = self.root / "home with $spaces"
        self.client = self.root / "client"
        self.client.mkdir()
        for name in ("assets", "libraries"):
            (self.client / name).mkdir()
        for name in ("client.jar", "version.json"):
            (self.client / name).touch()
        self.env = dict(HOME=str(self.home), DISPLAY=":55", WAYLAND_DISPLAY="wayland-0", PATH=os.defpath)
        self.workspace = self.home / ".local/share/xj380-hmcl"

    def run_script(self, script, *args, check=True):
        # Keep variable expansion and argument boundaries in Bash, including the real final "$@".
        source = (PROFILE / script).read_text()
        source = source.replace("busybox=/apps/busybox/busybox", "busybox=env")
        source = source.replace("launcher=/usr/share/hmcl", "launcher=" + shlex.quote(str(PROFILE)))
        source = source.replace("client=/usr/share/minecraft-client/1.20.4", "client=" + shlex.quote(str(self.client)))
        source = source.replace("exec /usr/bin/java17", "capture_java")
        capture = r'''
capture_java() {
    printf '%s\0' "$PWD" "${DISPLAY-}" "${WAYLAND_DISPLAY-}" "${GDK_BACKEND-}" \
        "${EGL_PLATFORM-}" "${ALSOFT_DRIVERS-}" "${LD_PRELOAD-}" "$@"
}
'''
        result = subprocess.run(["bash", "-c", capture + source, script, *args], check=check,
                                capture_output=True, text=True, env=self.env)
        if not check:
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, "")
        return result.stdout.split("\0")[:-1]

    def test_first_launch_is_private_and_relaunch_preserves_user_files(self):
        run = self.run_script("hmcl")
        self.assertEqual(run[:4], [str(self.workspace), ":55", "wayland-0", "x11"])
        self.assertIn("-Duser.home=" + str(self.home), run)
        self.assertEqual(run[-2:], ["-jar", str(PROFILE / "HMCL.jar")])
        game = self.workspace / ".minecraft"
        instance = game / "versions/1.20.4"
        self.assertEqual(game.stat().st_mode & 0o777, 0o700)
        self.assertEqual((game / "assets").resolve(), self.client / "assets")
        self.assertEqual((instance / "1.20.4.json").resolve(), self.client / "version.json")
        self.assertFalse((self.workspace / ".hmcl").exists())
        settings = instance / ".hmcl/config/instance-game-settings.json"
        config = json.loads(settings.read_text())
        self.assertEqual(config["commandWrapper"], "/usr/bin/hmcl-minecraft")
        self.assertEqual(config["customJavaPath"], JVM)
        self.assertEqual(set(config["overrideProperties"]), set(config) - {"$schema", "overrideProperties"})
        settings.write_text('{"maxMemory": 1700}')
        (game / "options.txt").write_text("renderDistance:9\n")
        (game / "libraries").unlink()
        (game / "libraries").mkdir()
        self.run_script("hmcl")
        self.assertEqual(settings.read_text(), '{"maxMemory": 1700}')
        self.assertEqual((game / "options.txt").read_text(), "renderDistance:9\n")
        self.assertFalse((game / "libraries").is_symlink())

    def test_missing_session_or_invalid_home_never_seeds_a_workspace(self):
        for name, value in [("DISPLAY", ""), ("WAYLAND_DISPLAY", ""), ("HOME", "relative")]:
            with self.subTest(name=name):
                original = self.env[name]
                self.env[name] = value
                self.run_script("hmcl", check=False)
                self.env[name] = original
                self.assertFalse(self.workspace.exists())

    def test_only_game_drops_x11_and_receives_hmcl_arguments_unchanged(self):
        self.env.update(GDK_BACKEND="x11", XAUTHORITY="/private/session")
        args = ["-Xmx2048m", "-cp", "dir with spaces/lib.jar", "main", "--username", "player", "", "*"]
        run = self.run_script("hmcl-minecraft", JVM, *args)
        self.assertEqual(run[1:6], ["", "wayland-0", "", "wayland", "oss"])
        self.assertTrue(run[6].endswith("/xj380-audio/libxj380_oss.so"))
        self.assertEqual(run[-len(args):], args)
        self.run_script("hmcl-minecraft", "/other/java", check=False)

    def test_image_build_never_replaces_an_existing_disk(self):
        disk = self.root / "save.img"
        disk.write_bytes(b"existing world")
        with self.assertRaises(FileExistsError):
            hmcl_image.build(disk, {}, {})
        self.assertEqual(disk.read_bytes(), b"existing world")

    def test_local_only_lock_and_verified_snapshot(self):
        lock = hmcl_image.load_lock()
        path = self.root / "bad.json"
        for broken in (dict(lock, release_image_inclusion=True), dict(lock, packages=lock["packages"][1:])):
            path.write_text(json.dumps(broken))
            with self.assertRaises(ValueError):
                hmcl_image.load_lock(path)
        (self.root / lock["packages"][0]["archive"]).write_bytes(b"changed")
        with patch.object(hmcl_image, "CACHE", self.root), self.assertRaisesRegex(ValueError, "damaged"):
            hmcl_image.copy_inputs(lock, self.root / "snapshot")

    def test_gtk_merge_preserves_existing_libraries(self):
        hmcl_image.install_library(self.root, "libtest.so", b"base")
        with self.assertRaises(ValueError):
            hmcl_image.install_library(self.root, "libtest.so", b"overlay")
        self.assertEqual((self.root / "usr/lib/libtest.so").read_bytes(), b"base")

    def test_offline_boot_uses_probed_hda_and_escapes_image_name(self):
        with patch.object(hmcl_image.ninja_build, "qemu_hda_codec", return_value="hda-output"):
            cmd = hmcl_image.qemu_command(self.root / "a,b.img", "none")
        self.assertIn("hda-output,audiodev=snd0", cmd)
        self.assertIn("virtio-vga-gl", cmd)
        self.assertEqual(cmd[cmd.index("-nic") + 1], "none")
        self.assertIn("a,,b.img", cmd[cmd.index("-drive") + 1])


if __name__ == "__main__":
    unittest.main()
