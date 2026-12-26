# SPDX-License-Identifier: Apache-2.0
"""Check that diagnostic probes preserve the desktop launch and its environment."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import run_kde_qemu as runner


class KdeDiagnosticsTests(unittest.TestCase):
    def test_direct_kde_image_discovery_describes_only_the_mouse(self):
        with tempfile.TemporaryDirectory(prefix="xj380-kde-mouse-") as name:
            root = Path(name)
            subprocess.run(["sh", "tools/stage_desktop_session.sh", str(root)], cwd=runner.ROOT,
                           env={**os.environ, "IMAGE_DESKTOP": "kde"}, check=True)
            event = root / "sys/devices/virtual/input/input1/event1"
            self.assertEqual((root / "sys/class/input/event1").resolve(strict=True), event)
            self.assertEqual((root / "sys/dev/char/13:65").resolve(strict=True), event)
            self.assertEqual((event / "dev").read_text().strip(), "13:65")
            self.assertIn("DEVNAME=input/event1", (event / "uevent").read_text())
            db = (root / "run/udev/data/c13:65").read_text()
            self.assertIn("E:ID_INPUT_MOUSE=1\n", db)
            self.assertNotIn("KEYBOARD", db)

    def test_desktop_staging_provides_the_linux_bash_compatibility_path(self):
        with tempfile.TemporaryDirectory(prefix="xj380-kde-shell-") as name:
            root = Path(name)
            subprocess.run(["sh", "tools/stage_desktop_session.sh", str(root)], cwd=runner.ROOT,
                           env={**os.environ, "IMAGE_DESKTOP": "kde"}, check=True)
            bash = root / "bin/bash"
            self.assertTrue(bash.is_symlink())
            self.assertEqual(os.readlink(bash), "../usr/bin/bash")

    def test_kde_qemu_runner_provides_a_virtio_user_network(self):
        source = (runner.ROOT / "tests/run_kde_qemu.py").read_text()
        self.assertIn('"-nic", "user,model=virtio-net-pci"', source)

    def test_staged_libudev_coldplugs_the_mouse(self):
        libudev = runner.ROOT / "Bf/xbps-root/usr/lib/libudev.so.1"
        sandbox = shutil.which("bwrap")
        if not libudev.is_file() or not sandbox:
            self.skipTest("requires the staged XBPS libudev and bubblewrap")
        namespace = [sandbox, "--unshare-user", "--ro-bind", "/", "/"]
        if subprocess.run(namespace + ["--", "/bin/true"], capture_output=True).returncode:
            self.skipTest("bubblewrap user namespaces are unavailable")
        with tempfile.TemporaryDirectory(prefix="xj380-kde-udev-") as name:
            root = Path(name)
            subprocess.run(["sh", "tools/stage_desktop_session.sh", str(root)], cwd=runner.ROOT,
                           env={**os.environ, "IMAGE_DESKTOP": "kde"}, check=True)
            result = subprocess.run(namespace + [
                "--ro-bind", str(root / "sys"), "/sys",
                "--tmpfs", "/run", "--ro-bind", str(root / "run/udev"), "/run/udev",
                "--ro-bind", str(libudev.resolve()), "/run/libudev-test.so",
                "--", sys.executable, "-c", """
import ctypes as c
import os
import sys

lib = c.CDLL(sys.argv[1])
pointer = c.c_void_p
for name in (
    'udev_new', 'udev_enumerate_new', 'udev_enumerate_get_list_entry',
    'udev_device_new_from_devnum', 'udev_list_entry_get_next',
):
    getattr(lib, name).restype = pointer
for name in ('udev_device_get_devnode', 'udev_device_get_property_value', 'udev_list_entry_get_name'):
    getattr(lib, name).restype = c.c_char_p

context = pointer(lib.udev_new())
scan = pointer(lib.udev_enumerate_new(context))
assert lib.udev_enumerate_add_match_subsystem(scan, b'input') == 0
assert lib.udev_enumerate_add_match_is_initialized(scan) == 0
assert lib.udev_enumerate_scan_devices(scan) == 0
entry = pointer(lib.udev_enumerate_get_list_entry(scan))
paths = []
while entry:
    paths.append(lib.udev_list_entry_get_name(entry))
    entry = pointer(lib.udev_list_entry_get_next(entry))
assert b'/sys/devices/virtual/input/input1/event1' in paths, paths
device = pointer(lib.udev_device_new_from_devnum(context, c.c_char(b'c'), c.c_ulong(os.makedev(13, 65))))
assert device, 'libudev could not resolve the input device number'
assert lib.udev_device_get_devnode(device) == b'/dev/input/event1'
assert lib.udev_device_get_property_value(device, b'ID_INPUT_MOUSE') == b'1'
""", "/run/libudev-test.so"], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)

    def run_production_session(self, probe_status=0, missing=None, hung_probe=False):
        """Run the real launcher with executable boundaries, not a copied launch policy."""
        with tempfile.TemporaryDirectory(prefix="xj380-wayland-info-") as temporary:
            work = Path(temporary)
            programs = {
                "wayland-info": ('#!/bin/sh\nprintf "registry display=%s runtime=%s\\n" '
                                 '"$WAYLAND_DISPLAY" "$XDG_RUNTIME_DIR"\n' +
                                 ('exec sleep 10\n' if hung_probe else f'exit {probe_status}\n')),
                "timeout": ('#!/bin/sh\n'
                            '[ "$1" = -k ] && [ "$2" = 2s ] && [ "$3" = 10s ] || exit 99\n' +
                            ('shift 3\nexec /usr/bin/timeout -k 0.1s 0.1s "$@"\n' if hung_probe else
                             'shift 3\nexec "$@"\n')),
                "dbus-run-session": '#!/bin/sh\necho session-bus\n[ "$1" = -- ] || exit 98\nshift\nexec "$@"\n',
                "startplasma-wayland": ('#!/bin/sh\nprintf "plasma display=%s socket=%s x11=%s auth=%s '
                                        'runtime=%s drm=%s bus=%s\\n" '
                                        '"${WAYLAND_DISPLAY-unset}" "${WAYLAND_SOCKET-unset}" '
                                        '"${DISPLAY-unset}" "${XAUTHORITY-unset}" '
                                        '"$XDG_RUNTIME_DIR" "$KWIN_DRM_DEVICES" '
                                        '"${DBUS_SESSION_BUS_ADDRESS-unset}"\n'),
                "kwin_wayland": '#!/bin/sh\nexit 0\n',
            }
            script = (runner.ROOT / "resources/desktop/xj380-plasma-session").read_text()
            for name, body in programs.items():
                target = work / name
                if name != missing:
                    target.write_text(body)
                    target.chmod(0o755)
                script = script.replace("/usr/bin/" + name, str(target))
            session = work / "session"
            session.write_text(script)
            return subprocess.run(["sh", str(session)], capture_output=True, text=True, timeout=5,
                                  env={**os.environ, "WAYLAND_DISPLAY": "wayland-test", "XDG_RUNTIME_DIR": str(work),
                                       "WAYLAND_SOCKET": "42", "DISPLAY": ":13", "XAUTHORITY": str(work / "xauth"),
                                       "DBUS_SESSION_BUS_ADDRESS": "stale-bus"})

    def assert_plasma_uses_its_own_display(self, result):
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertRegex(result.stdout, r"(?m)^plasma display=unset socket=unset x11=unset auth=unset "
                         r"runtime=\S+ drm=/dev/dri/card0 bus=unset$")

    def test_every_production_launch_probes_host_before_starting_plasma(self):
        for attempt in range(2):
            with self.subTest(attempt=attempt):
                result = self.run_production_session()
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("[xj380-wayland-info] phase=host begin", result.stdout)
                self.assertIn("registry display=wayland-test runtime=", result.stdout)
                self.assertIn("[xj380-wayland-info] phase=host exit=0", result.stdout)
                self.assertLess(result.stdout.index("registry display="), result.stdout.index("session-bus"))
                self.assert_plasma_uses_its_own_display(result)
                registry = next(line for line in result.stdout.splitlines() if line.startswith("registry "))
                plasma = next(line for line in result.stdout.splitlines() if line.startswith("plasma "))
                self.assertEqual(registry.split(" runtime=")[1], plasma.split(" runtime=")[1].split(" drm=")[0])

    def test_selected_kde_session_registers_kms_before_starting_linux_plasma(self):
        source = (runner.ROOT / "kmod/graphics/graphics.cpp").read_text()
        direct = source.index('const bool direct_kde = !installer_boot && desktop_session_is("kde");')
        register = source.index("xj380_kms_register(", direct)
        launch = source.index("xj380_launch_plasma_session()", register)
        self.assertLess(register, launch)
        self.assertIn("xj380_kms_authenticated_session, true", source[register:launch])
        self.assertIn("graphics: KDE direct DRM session ready", source[register:launch])
        self.assertIn("direct_kde || kms_test", source[direct:register])
        kernel_launch = (runner.ROOT / "special/module_abi.cpp").read_text()
        self.assertIn("options.credentials = XPCS_AUTHENTICATED_SESSION", kernel_launch)
        session = (runner.ROOT / "resources/desktop/xj380-plasma-session").read_text()
        self.assertIn("KWIN_DRM_DEVICES=/dev/dri/card0", session)

    def test_wayland_info_failure_does_not_prevent_desktop_startup(self):
        for status in (1, 7, 124, 137):
            with self.subTest(status=status):
                result = self.run_production_session(probe_status=status)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn(f"[xj380-wayland-info] phase=host exit={status}", result.stdout)
                self.assert_plasma_uses_its_own_display(result)

    def test_missing_probe_tools_are_logged_without_running_an_unbounded_probe(self):
        for missing in ("wayland-info", "timeout"):
            with self.subTest(missing=missing):
                result = self.run_production_session(missing=missing)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("[xj380-wayland-info] phase=host exit=127", result.stdout)
                self.assertIn("missing", result.stderr)
                self.assertNotIn("registry display=", result.stdout)
                self.assert_plasma_uses_its_own_display(result)

    def test_hung_wayland_info_times_out_and_desktop_still_starts(self):
        result = self.run_production_session(hung_probe=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("[xj380-wayland-info] phase=host exit=124", result.stdout)
        self.assert_plasma_uses_its_own_display(result)

    def test_xbps_desktop_packages_include_wayland_info_provider(self):
        packages = (runner.ROOT / "resources/desktop/plasma-packages.txt").read_text().splitlines()
        self.assertIn("wayland-utils", packages)

    def test_probe_failure_still_launches_production_session_with_original_platform(self):
        with tempfile.TemporaryDirectory(prefix="xj380-qt-session-") as temporary:
            work = Path(temporary)
            probe = work / "probe"
            probe.write_text('#!/bin/sh\nprintf "probe platform=%s args=%s\\n" "$QT_QPA_PLATFORM" "$*"\n'
                             'case "$*" in *--load*) exit 7 ;; esac\n')
            timeout = work / "timeout"
            timeout.write_text('#!/bin/sh\nshift 3\nexec "$@"\n')
            production = work / "production"
            production.write_text('#!/bin/sh\nprintf "production platform=%s debug=%s\\n" '
                                  '"$QT_QPA_PLATFORM" "$QT_DEBUG_PLUGINS"\n')
            for program in (probe, timeout, production):
                program.chmod(0o755)
            script = (runner.ROOT / "tests/fixtures/kde-qt-diagnostic-session.sh").read_text()
            for original, replacement in (("/usr/libexec/xj380/linux-qt-probe", probe),
                                           ("/usr/bin/timeout", timeout),
                                           ("/usr/libexec/xj380/plasma-session", production)):
                script = script.replace(original, str(replacement))
            session = work / "session"
            session.write_text(script)
            result = subprocess.run(["sh", str(session)], capture_output=True, text=True, timeout=5,
                                    env={**os.environ, "QT_QPA_PLATFORM": "original"})
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("phase=core exit=7", result.stdout)
            self.assertIn("probe platform=offscreen args=--gui", result.stdout)
            self.assertIn("probe platform=wayland args=--gui", result.stdout)
            self.assertTrue(result.stdout.endswith("production platform=original debug=1\n"), result.stdout)

    def test_staging_preserves_launcher_and_checks_guest_dependencies(self):
        with tempfile.TemporaryDirectory(prefix="xj380-qt-stage-") as temporary:
            work = Path(temporary)
            stage = work / "stage"
            session = stage / "usr/bin/xj380-plasma-session"
            session.parent.mkdir(parents=True)
            session.write_text("production launcher\n")
            binary = work / "probe"
            binary.write_bytes(b"test ELF placeholder")
            with mock.patch.object(runner, "validate_closure", return_value={"/probe": []}) as validate:
                report = runner.stage_qt_diagnostics(stage, binary)
            self.assertEqual((stage / "usr/libexec/xj380/plasma-session").read_text(), "production launcher\n")
            self.assertEqual((stage / "usr/libexec/xj380/linux-qt-probe").read_bytes(), binary.read_bytes())
            self.assertIn("phase=plasma begin", session.read_text())
            self.assertTrue(session.stat().st_mode & 0o111)
            self.assertEqual(report["dependencies"], {"/probe": []})
            self.assertIn("/usr/lib/qt6/plugins/platforms/libqwayland.so", validate.call_args.args[1])

    def test_dependency_failure_does_not_replace_launcher(self):
        with tempfile.TemporaryDirectory(prefix="xj380-qt-missing-") as temporary:
            work = Path(temporary)
            session = work / "stage/usr/bin/xj380-plasma-session"
            session.parent.mkdir(parents=True)
            session.write_text("production launcher\n")
            binary = work / "probe"
            binary.write_bytes(b"test ELF placeholder")
            with mock.patch.object(runner, "validate_closure", side_effect=ValueError("missing library")), \
                 self.assertRaisesRegex(ValueError, "missing library"):
                runner.stage_qt_diagnostics(work / "stage", binary)
            self.assertEqual(session.read_text(), "production launcher\n")

    def test_signal_probe_is_included_in_dependency_check(self):
        with tempfile.TemporaryDirectory(prefix="xj380-signal-stage-") as temporary:
            work = Path(temporary)
            stage = work / "stage"
            session = stage / "usr/bin/xj380-plasma-session"
            session.parent.mkdir(parents=True)
            session.write_text("production launcher\n")
            binary, signal_probe = work / "qt-probe", work / "signal-probe"
            binary.write_bytes(b"Qt ELF placeholder")
            signal_probe.write_bytes(b"signal ELF placeholder")
            with mock.patch.object(runner, "validate_closure", return_value={}) as validate:
                runner.stage_qt_diagnostics(stage, binary, signal_probe)
            self.assertIn("/usr/libexec/xj380/linux-signal-wait-probe", validate.call_args.args[1])
            self.assertEqual((stage / "usr/libexec/xj380/linux-signal-wait-probe").read_bytes(),
                             signal_probe.read_bytes())


if __name__ == "__main__":
    unittest.main()
