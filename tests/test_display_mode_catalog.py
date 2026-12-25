import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class DisplayModeCatalogTests(unittest.TestCase):
    def test_xapi_mode_calls_are_reachable_from_native_syscall_dispatch(self):
        source = (ROOT / "OpenXJ380/kernel/syscall/syscall.cpp").read_text()
        for syscall_name, handler_name in (
            ("XAPI_DISPLAY_GET_MODE_COUNT", "do_xapi_DisplayGetModeCount"),
            ("XAPI_DISPLAY_GET_MODE", "do_xapi_DisplayGetMode"),
            ("XAPI_DISPLAY_GET_CURRENT", "do_xapi_DisplayGetCurrent"),
            ("XAPI_DISPLAY_SET_MODE", "do_xapi_DisplaySetMode"),
            ("XAPI_DISPLAY_GET_CHANGE_STATUS", "do_xapi_DisplayGetChangeStatus"),
        ):
            self.assertIn(f"case {syscall_name}:", source)
            self.assertIn(handler_name, source)

    def test_display_mode_abi_is_exported_to_loadable_graphics_module(self):
        source = (ROOT / "OpenXJ380/kernel/display_mode.cpp").read_text()
        for symbol in (
            "display_mode_count",
            "display_mode_get",
            "display_mode_find",
            "display_mode_current",
            "display_mode_set_runtime_available",
            "display_mode_set_current",
        ):
            self.assertIn(f"EXPORT_SYMBOL({symbol});", source)

    def test_gop_catalog_filters_invalid_modes_and_marks_current_mode(self):
        compiler = shutil.which("g++")
        if not compiler:
            self.skipTest("A host C++ compiler is required")
        with tempfile.TemporaryDirectory(prefix="xj380-display-mode-") as folder:
            binary = Path(folder) / "display-mode"
            subprocess.run(
                [
                    compiler,
                    "-std=gnu++17",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-I",
                    str(ROOT / "include"),
                    "-I",
                    str(ROOT / "OpenXJ380/include"),
                    str(ROOT / "tests/display_mode_catalog_harness.cpp"),
                    "-o",
                    str(binary),
                ],
                check=True,
                timeout=60,
            )
            subprocess.run([binary], check=True, timeout=10)
