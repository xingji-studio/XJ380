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
