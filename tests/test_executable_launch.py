"""Exercise the real desktop ELF probe and dispatch with native and Linux fixtures."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ExecutableLaunchTests(unittest.TestCase):
    def test_content_detection_and_launch(self):
        with tempfile.TemporaryDirectory(prefix="xj380-launch-") as directory:
            tmp = Path(directory)
            for target, source in (("xlaunch_api.inc", "user/xapi/include/xlaunch.h"),
                                   ("executable.inc", "user/xapi/executable.cpp"),
                                   ("launch.inc", "user/xapi/launch.cpp")):
                text = (ROOT / source).read_text()
                (tmp / target).write_text(re.sub(r'^#(?:include|pragma).*$', '', text, flags=re.M))
            entry = tmp / "entry.c"
            entry.write_text("void xapi_start(void) {}\nvoid other_start(void) {}\n")
            common = ["cc", "-nostdlib", "-fno-pie", "-no-pie"]
            crt = str(ROOT / "user/xapi/arch/x86_64/crt0.S")
            for name, symbol, sources in (("native", "xapi_start", [str(entry), crt]),
                                          ("legacy", "xapi_start", [str(entry)]),
                                          ("jump", "_start", [str(entry), crt]),
                                          ("linux-static", "other_start", [str(entry)])):
                subprocess.run(common + ["-Wl,-e," + symbol, *sources, "-o", str(tmp / name)], check=True)
            subprocess.run(["objcopy", "--remove-section", ".note.xj380.environment", str(tmp / "jump")], check=True)
            subprocess.run(["strip", "--strip-all", "-o", str(tmp / "stripped"), str(tmp / "native")], check=True)
            shutil.copy2(tmp / "native", tmp / "native-renamed.bin")
            shutil.copy2("/bin/true", tmp / "linux")
            shutil.copy2("/bin/true", tmp / "linux.elf")
            (tmp / "script").write_text("#!" + str(tmp / "linux") + "\necho ignored\n")
            (tmp / "env-script").write_text("#!/usr/bin/env sh\necho ignored\n")
            (tmp / "loop").write_text("#!" + str(tmp / "loop") + "\n")
            (tmp / "bad-interpreter").write_text("#!relative\n")
            (tmp / "document").write_text("ordinary text")
            (tmp / "music.MP3").write_bytes(b"ID3" + bytes(9))
            shutil.copy2(tmp / "native", tmp / "sound.WAV")
            (tmp / "empty").touch()
            os.mkfifo(tmp / "fifo")
            (tmp / "truncated").write_bytes(b"\x7fELF")
            image = bytearray((tmp / "linux").read_bytes())
            image[24:32] = bytes(8)
            (tmp / "shared.so").write_bytes(image)
            image[18:20] = bytes(2)
            (tmp / "bad-arch").write_bytes(image)
            binary = tmp / "test"
            subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                            "-fsanitize=address,undefined", "-fno-pie", "-no-pie", "-I", str(tmp),
                            str(ROOT / "tests/executable_launch_harness.cpp"), "-o", str(binary)], check=True)
            subprocess.run([str(binary), str(tmp)], check=True, timeout=15,
                           env={**os.environ, "UBSAN_OPTIONS": "halt_on_error=1"})


if __name__ == "__main__":
    unittest.main()
