"""Exercise production XINGJI account state transitions with a deterministic XHTTP peer."""
from pathlib import Path
import os
import re
import struct
import subprocess
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[1]


def avatar_png(width=160, height=80):
    """A centered square crop should contain yellow and cyan, with no red sidebars."""
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    colors = [bytes(rgb) for rgb in [(255, 0, 0), (255, 210, 0), (0, 245, 220), (255, 0, 0)]]
    row = b"\0" + b"".join(colors[x * 4 // width] for x in range(width))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(row * height)) + chunk(b"IEND", b""))


class XingjiAccountTests(unittest.TestCase):
    def test_account_storage_is_private(self):
        for root in (ROOT, ROOT / "OpenXJ380"):
            header = (root / "user/xapi/include/xauth.h").read_text()
            self.assertNotRegex(header, r"(?i)online_?account|sxah_|xonline_")
        self.assertNotRegex((ROOT / "user/xapi/network/xauth.cpp").read_text(), r"(?i)online_?account|sxah_")

    def test_device_login(self):
        with tempfile.TemporaryDirectory(prefix="xingji-login-") as directory:
            work = Path(directory)
            for name in ("xnet.h", "xtls.h", "xhttp.h", "xapi_json.h"):
                source = (ROOT / "user/xapi/include" / name).read_text()
                (work / name).write_text(source.replace('#include "./liballoc/alloc.h"', ''))
            src = ROOT / "user/ctrlmenu"
            client = (src / "cm_xingji_client.cpp").read_text()
            (work / "client.inc").write_text(re.sub(r"^#include.*$", "", client, flags=re.M))
            (work / "cm_xingji_client.h").write_bytes((src / "cm_xingji_client.h").read_bytes())
            (work / "syscall").mkdir()
            private = "syscall/sxah_online_account.h"
            (work / private).write_bytes((ROOT / "OpenXJ380/include" / private).read_bytes())
            (work / "cm_xingji_avatar.h").write_bytes((src / "cm_xingji_avatar.h").read_bytes())
            (work / "avatar.png").write_bytes(avatar_png())
            (work / "oversize.png").write_bytes(avatar_png(513, 1))
            (work / "json.inc").write_bytes((ROOT / "user/xapi/algorithm/json_impl.inc").read_bytes())
            binary = work / "client-test"
            subprocess.run(["g++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-fno-pie", "-no-pie", "-I", work,
                            ROOT / "tests/xingji_account_harness.cpp", src / "cm_xingji_avatar.cpp",
                            "-o", binary], check=True)
            subprocess.run([binary], check=True, timeout=15, cwd=work,
                           env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0", "UBSAN_OPTIONS": "halt_on_error=1"})
