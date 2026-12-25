import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class DisplayModeCatalogTests(unittest.TestCase):
    def test_runtime_transaction_has_a_vmware_svga_path(self):
        source = (ROOT / "kmod/graphics/gpu_runtime.cpp").read_text()
        self.assertIn("const bool vmware = state.pci.vendor == 0x15ad;", source)
        self.assertIn("state.vmware.restart(width, height)", source)
        self.assertIn("state.vmware_cpu.restart(width, height)", source)
        self.assertIn("state.vmware.configure_display(width, height)", source)
        self.assertIn("state.pci.vendor == 0x1af4 || state.pci.vendor == 0x15ad", source)

    def test_control_center_exposes_the_runtime_mode_catalog(self):
        config = (ROOT / "resources/ctrlmenu.settings").read_text()
        source = (ROOT / "user/ctrlmenu/cm_settings.cpp").read_text()
        self.assertIn("dynamic|display_modes", config)
        self.assertIn("xapi_DisplayGetModeCount", source)
        self.assertIn("xapi_DisplaySetMode", source)
        self.assertIn("CM_DISPLAY_MODE_BASE", source)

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
            "display_mode_set_backend_catalog",
        ):
            self.assertIn(f"EXPORT_SYMBOL({symbol});", source)

    def test_backend_catalog_is_the_only_runtime_provider_result(self):
        source = (ROOT / "OpenXJ380/kernel/display_mode.cpp").read_text()
        self.assertIn("g_backend_modes[2][XJ_DISPLAY_MODE_MAX]", source)
        self.assertIn("XJ_DISPLAY_MODE_SOURCE_BACKEND", source)
        self.assertIn("XJ_DISPLAY_MODE_VALIDATION_BACKEND", source)
        self.assertIn("__atomic_store_n(&g_backend_mode_count, valid_count, __ATOMIC_RELEASE)", source)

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
