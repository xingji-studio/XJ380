import os
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def generated_ninja_text(clear_run: bool = False) -> str:
    with tempfile.NamedTemporaryFile(suffix=".ninja") as out:
        env = os.environ.copy()
        if clear_run:
            env["OPENXJ380CONFIG_CLEAR_RUN"] = "1"
        else:
            env.pop("OPENXJ380CONFIG_CLEAR_RUN", None)
        subprocess.run(
            ["python3", "tools/gen_ninja.py", "--out", out.name],
            cwd=ROOT,
            check=True,
            env=env,
        )
        return Path(out.name).read_text(encoding="utf-8")


class GenNinjaDependencyTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.text = generated_ninja_text()

    def test_xapi_objects_use_compiler_depfiles(self) -> None:
        self.assertIn("rule xapi_cxx\n", self.text)
        self.assertIn("depfile = $out.d\n", self.text)
        self.assertIn("deps = gcc\n", self.text)

    def test_user_objects_use_compiler_depfiles(self) -> None:
        self.assertIn("rule user_cxx_custom\n", self.text)
        self.assertIn("rule user_cc_custom\n", self.text)
        self.assertIn("rule browser_hosted_cxx\n", self.text)
        self.assertIn("out/ccompat-demo.elf.o", self.text)
        self.assertIn("-std=c11 -fno-stack-protector -fno-strict-aliasing -fshort-wchar -nostdinc -I ./user/xapi/include -MMD -MP", self.text)

    def test_stardust_objects_keep_compiler_depfile_flags(self) -> None:
        self.assertIn("rule stardust_cxx\n", self.text)
        self.assertIn("build out/stardustui/helloworld/obj/helloworld.o: stardust_cxx", self.text)
        self.assertIn("-Iframeworks/StardustUI/includes -DXJ380 -O", self.text)
        self.assertIn("-Wno-write-strings -MMD -MP\n", self.text)


class GenNinjaLogTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.text = generated_ninja_text()

    def test_compile_rules_use_bracketed_concise_descriptions(self) -> None:
        self.assertIn("description = \x1b[1;35m[ASM]\x1b[0m $in -> $out\n", self.text)
        self.assertIn("description = \x1b[1;32m[CC]\x1b[0m $in -> $out\n", self.text)
        self.assertIn("description = \x1b[1;36m[CXX]\x1b[0m $in -> $out\n", self.text)
        self.assertNotIn("description = CPP $in -> $out\n", self.text)

    def test_link_and_utility_rules_keep_short_action_labels(self) -> None:
        self.assertIn("description = \x1b[1;33m[LD]\x1b[0m $out\n", self.text)
        self.assertIn("description = \x1b[1;34m[CP]\x1b[0m $in -> $out\n", self.text)
        self.assertIn("description = \x1b[1;35m[GEN]\x1b[0m build.ninja\n", self.text)
        self.assertNotIn("description = LINK $out\n", self.text)
        self.assertNotIn("LINK browser objects", self.text)


class GenNinjaDiagnosticColorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.text = generated_ninja_text()

    def test_compiler_diagnostics_force_color_under_ninja(self) -> None:
        self.assertIn("DIAGNOSTIC_COLOR = -fdiagnostics-color=always\n", self.text)
        self.assertIn("C_FLAGS = $DIAGNOSTIC_COLOR $OPT_FLAG", self.text)
        self.assertIn("CPP_FLAGS = $DIAGNOSTIC_COLOR $OPT_FLAG", self.text)
        self.assertIn("$user_cxx $diagnostic_color $opt", self.text)
        self.assertIn("$user_cc $diagnostic_color $opt", self.text)

    def test_rust_diagnostics_force_color_under_ninja(self) -> None:
        self.assertIn("RUST_DIAGNOSTIC_COLOR = --color always\n", self.text)
        self.assertIn("RUST_FLAGS = $RUST_DIAGNOSTIC_COLOR --edition=2024", self.text)


class GenNinjaKernelProviderTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.text = generated_ninja_text()
        cls.clear_text = generated_ninja_text(clear_run=True)

    def test_provider_entry_points_are_replaced_by_special_sources(self) -> None:
        self.assertNotIn("build out/OpenXJ380/kernel/main.o:", self.text)
        self.assertNotIn("build out/OpenXJ380/kernel/syscall/syscall.o:", self.text)
        self.assertIn("build out/special/main.o: special_cxx special/main.cpp", self.text)
        self.assertIn("build out/special/syscall.o: special_cxx special/syscall.cpp", self.text)
        self.assertIn("build out/special/module_abi.o: special_cxx special/module_abi.cpp", self.text)

    def test_special_sources_do_not_receive_provider_clear_run_macro(self) -> None:
        special_flags = next(line for line in self.text.splitlines() if line.startswith("SPECIAL_CPP_FLAGS ="))
        self.assertNotIn("OPENXJ380CONFIG_CLEAR_RUN", special_flags)
        special_main = (ROOT / "special/main.cpp").read_text(encoding="utf-8")
        self.assertNotIn("openxj380/config.h", special_main)
        self.assertNotIn("OPENXJ380_INPUT_OUTPUT_DISABLED", special_main)
        self.assertNotIn("OPENXJ380_GUI_DISABLED", special_main)

    def test_clear_run_ps2_irqs_route_to_xj380_handlers(self) -> None:
        provider_keyboard = (ROOT / "OpenXJ380/driver/ps2/keyboard.cpp").read_text(encoding="utf-8")
        provider_mouse = (ROOT / "OpenXJ380/driver/ps2/mouse.cpp").read_text(encoding="utf-8")
        graphics_module = (ROOT / "kmod/graphics/graphics.cpp").read_text(encoding="utf-8")
        self.assertIn("event.route = OPENXJ380_INPUT_ROUTE_XJ380_PS2_IRQ", provider_keyboard)
        self.assertIn("OpenXJ380Socket_KeyboardInterrupt(&event)", provider_keyboard)
        self.assertIn("event.route = OPENXJ380_INPUT_ROUTE_XJ380_PS2_IRQ", provider_mouse)
        self.assertIn("OpenXJ380Socket_MouseInterrupte(&event)", provider_mouse)
        self.assertIn("c_keyboard_handler(event->regs, event->error_code)", graphics_module)
        self.assertIn("c_mouse_handler(event->regs, event->error_code)", graphics_module)

    def test_graphics_worker_dispatches_keyboard_characters_to_user_windows(self) -> None:
        graphics_module = (ROOT / "kmod/graphics/graphics.cpp").read_text(encoding="utf-8")
        self.assertIn("uint8_t value = get_keyboard_input()", graphics_module)
        self.assertIn("MSG_CHAR : MSG_SPCHAR", graphics_module)
        self.assertGreaterEqual(graphics_module.count("graphics_dispatch_keyboard_character();"), 2)

    def test_provider_userland_is_excluded_and_product_userland_remains(self) -> None:
        self.assertNotIn("OpenXJ380/user/", self.text)
        self.assertIn("build out/init.elf.o: user_cxx_custom user/init.cpp", self.text)
        self.assertIn("build out/init.elf: user_ld", self.text)

    def test_product_graphics_are_isolated_in_graphics_module(self) -> None:
        kernel_link = next(line for line in self.text.splitlines() if line.startswith("build out/kernel.krl:"))
        self.assertNotIn("out/graphics/", kernel_link)
        self.assertNotIn("out/driver/fbdev.o", kernel_link)
        self.assertIn("build out/graphics.sys: kmod_link", self.text)
        self.assertIn("graphics/graphics/window/windowm.o", self.text)
        self.assertIn("graphics/driver/ps2/keyboard.o", self.text)
        self.assertIn("graphics/driver/ps2/mouse.o", self.text)

    def test_clear_run_macro_is_scoped_to_provider_kernel(self) -> None:
        cpp_flags_default = next(line for line in self.text.splitlines() if line.startswith("CPP_FLAGS ="))
        c_flags_default = next(line for line in self.text.splitlines() if line.startswith("C_FLAGS ="))
        self.assertIn("-DOPENXJ380CONFIG_CLEAR_RUN", cpp_flags_default)
        self.assertIn("-DOPENXJ380CONFIG_CLEAR_RUN", c_flags_default)
        cpp_flags = next(line for line in self.clear_text.splitlines() if line.startswith("CPP_FLAGS ="))
        kmod_flags = next(line for line in self.clear_text.splitlines() if line.startswith("KMOD_CXXFLAGS ="))
        self.assertIn("-DOPENXJ380CONFIG_CLEAR_RUN", cpp_flags)
        self.assertNotIn("OPENXJ380CONFIG_CLEAR_RUN", kmod_flags)
        self.assertIn("graphics/kmod/graphics/graphics.o", self.clear_text)
        self.assertIn("graphics/graphics/window/windowm.o", self.clear_text)
        self.assertIn("graphics/driver/ps2/keyboard.o", self.clear_text)
        self.assertIn("graphics/hankaku.o", self.clear_text)


if __name__ == "__main__":
    unittest.main()
