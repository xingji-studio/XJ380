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
        self.assertIn("h2|tr:ctrlmenu.config_system.display", config)
        self.assertNotIn("h3|tr:ctrlmenu.config_system.display", config)
        self.assertIn("dynamic|display_modes", config)
        self.assertIn("xapi_DisplayGetModeCount", source)
        self.assertIn("xapi_DisplaySetMode", source)
        self.assertIn("xapi_DisplayConfirmMode", source)
        self.assertIn("cm_display_open()", source)
        self.assertIn("XJ_DISPLAY_MODE_REVERT", source)

    def test_xapi_mode_calls_are_reachable_from_native_syscall_dispatch(self):
        source = (ROOT / "OpenXJ380/kernel/syscall/syscall.cpp").read_text()
        for syscall_name, handler_name in (
            ("XAPI_DISPLAY_GET_MODE_COUNT", "do_xapi_DisplayGetModeCount"),
            ("XAPI_DISPLAY_GET_MODE", "do_xapi_DisplayGetMode"),
            ("XAPI_DISPLAY_GET_CURRENT", "do_xapi_DisplayGetCurrent"),
            ("XAPI_DISPLAY_SET_MODE", "do_xapi_DisplaySetMode"),
            ("XAPI_DISPLAY_CONFIRM_MODE", "do_xapi_DisplayConfirmMode"),
            ("XAPI_DISPLAY_GET_CHANGE_STATUS", "do_xapi_DisplayGetChangeStatus"),
        ):
            self.assertIn(f"case {syscall_name}:", source)
            self.assertIn(handler_name, source)

    def test_display_mode_calls_are_reachable_from_active_special_dispatch(self):
        source = (ROOT / "special/syscall.cpp").read_text()
        for syscall_name in (
            "XAPI_DISPLAY_GET_MODE_COUNT",
            "XAPI_DISPLAY_GET_MODE",
            "XAPI_DISPLAY_GET_CURRENT",
            "XAPI_DISPLAY_SET_MODE",
            "XAPI_DISPLAY_CONFIRM_MODE",
            "XAPI_DISPLAY_GET_CHANGE_STATUS",
        ):
            self.assertIn(f"case {syscall_name}:", source)

    def test_display_mode_ids_do_not_overlap_permission_abi(self):
        header = (ROOT / "include/syscall/pxapi.h").read_text()
        permission_pattern = (
            r"XAPI_(?:LIFT_PERMISSIONS|GET_CURRENT_PERMISSIONS|REQUEST_PERMISSIONS|SPAWN_INHERITED|QUERY_FILE_ACCESS)"
        )
        for display_id in ("7512", "7513", "7514", "7515", "7516", "7517"):
            self.assertRegex(header, rf"XAPI_DISPLAY_[A-Z_]+\s+{display_id}")
            self.assertNotRegex(header, rf"{permission_pattern}\s+{display_id}")

    def test_display_mode_abi_is_exported_to_loadable_graphics_module(self):
        source = (ROOT / "OpenXJ380/kernel/display_mode.cpp").read_text()
        for symbol in (
            "display_mode_count",
            "display_mode_get",
            "display_mode_find",
            "display_mode_current",
            "display_mode_set_runtime_available",
            "display_mode_set_current",
            "display_mode_get_edid_mode_count",
            "display_mode_get_edid_mode",
            "display_mode_load_persistent",
            "display_mode_save_persistent",
            "display_mode_set_backend_catalog",
        ):
            self.assertIn(f"EXPORT_SYMBOL({symbol});", source)

    def test_backend_catalog_is_the_only_runtime_provider_result(self):
        source = (ROOT / "OpenXJ380/kernel/display_mode.cpp").read_text()
        self.assertIn("g_backend_modes[2][XJ_DISPLAY_MODE_MAX]", source)
        self.assertIn("XJ_DISPLAY_MODE_SOURCE_BACKEND", source)
        self.assertIn("XJ_DISPLAY_MODE_VALIDATION_BACKEND", source)
        self.assertIn("__atomic_store_n(&g_backend_mode_count, valid_count, __ATOMIC_RELEASE)", source)

    def test_default_mode_and_confirmation_rollback_are_explicit(self):
        header = (ROOT / "include/graphics/display_mode.h").read_text()
        source = (ROOT / "kmod/graphics/gpu_runtime.cpp").read_text()
        self.assertIn("XJ_DISPLAY_MODE_DEFAULT", header)
        self.assertIn("XJ_DISPLAY_CHANGE_CONFIRMING", header)
        self.assertIn("XJ_DISPLAY_CHANGE_ROLLED_BACK", header)
        self.assertIn("15000000000ULL", source)
        self.assertIn("gpu_now_ns() >= deadline", source)
        self.assertIn("display confirmation expired; rolling back", source)
        self.assertIn("/config/graphics/display.conf", (ROOT / "OpenXJ380/kernel/display_mode.cpp").read_text())

    def test_runtime_provider_consumes_edid_dimensions_before_standard_candidates(self):
        source = (ROOT / "kmod/graphics/gpu_runtime.cpp").read_text()
        self.assertIn("display_mode_get_edid_mode_count()", source)
        self.assertIn("display_mode_get_edid_mode(index, &edid_mode)", source)
        self.assertIn("{1920, 1080}", source)

    def test_kernel_edid_discovery_is_exported_and_boot_capture_is_complete(self):
        source = (ROOT / "OpenXJ380/kernel/display_mode.cpp").read_text()
        self.assertIn("display_mode_get_edid_mode_count", source)
        self.assertIn("display_mode_get_edid_mode", source)
        boot = (ROOT / "boot/include/gop_probe.h").read_text()
        self.assertIn("gop_probe_edid(&gop_probe_active_edid, &GopProbe.active)", boot)
        boot_main = (ROOT / "boot/bootx64.c").read_text()
        self.assertIn("if (GopProbe.captured_modes == 0) gop_probe_catalog();", boot_main)

    def test_vmware_acceptance_host_separates_virtual_capability_from_window_size(self):
        source = (ROOT / "tests/vmware_desktop_host.py").read_text()
        self.assertIn('"svga.maxWidth": "1920"', source)
        self.assertIn('"svga.maxHeight": "1080"', source)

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
