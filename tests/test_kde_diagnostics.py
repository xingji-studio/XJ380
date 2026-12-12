# SPDX-License-Identifier: Apache-2.0
"""Check that diagnostic probes preserve the desktop launch and its environment."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

import run_kde_qemu as runner


class KdeDiagnosticsTests(unittest.TestCase):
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
                "startplasma-wayland": ('#!/bin/sh\nprintf "plasma display=%s runtime=%s backend=%s bus=%s\\n" '
                                        '"$WAYLAND_DISPLAY" "$XDG_RUNTIME_DIR" "$KWIN_WAYLAND_BACKEND" '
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
                                       "DBUS_SESSION_BUS_ADDRESS": "stale-bus"})

    def test_every_production_launch_probes_host_before_starting_plasma(self):
        for attempt in range(2):
            with self.subTest(attempt=attempt):
                result = self.run_production_session()
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("[xj380-wayland-info] phase=host begin", result.stdout)
                self.assertIn("registry display=wayland-test runtime=", result.stdout)
                self.assertIn("[xj380-wayland-info] phase=host exit=0", result.stdout)
                self.assertLess(result.stdout.index("registry display="), result.stdout.index("session-bus"))
                self.assertTrue(result.stdout.rstrip().endswith("backend=wayland bus=unset"), result.stdout)
                registry = next(line for line in result.stdout.splitlines() if line.startswith("registry "))
                plasma = next(line for line in result.stdout.splitlines() if line.startswith("plasma "))
                self.assertEqual(registry.removeprefix("registry "), plasma.removeprefix("plasma ").split(" backend=")[0])

    def test_wayland_info_failure_does_not_prevent_desktop_startup(self):
        for status in (1, 7, 124, 137):
            with self.subTest(status=status):
                result = self.run_production_session(probe_status=status)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn(f"[xj380-wayland-info] phase=host exit={status}", result.stdout)
                self.assertIn("plasma display=", result.stdout)

    def test_missing_probe_tools_are_logged_without_running_an_unbounded_probe(self):
        for missing in ("wayland-info", "timeout"):
            with self.subTest(missing=missing):
                result = self.run_production_session(missing=missing)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("[xj380-wayland-info] phase=host exit=127", result.stdout)
                self.assertIn("missing", result.stderr)
                self.assertNotIn("registry display=", result.stdout)
                self.assertIn("plasma display=", result.stdout)

    def test_hung_wayland_info_times_out_and_desktop_still_starts(self):
        result = self.run_production_session(hung_probe=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("[xj380-wayland-info] phase=host exit=124", result.stdout)
        self.assertIn("plasma display=", result.stdout)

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
