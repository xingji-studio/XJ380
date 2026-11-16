"""Exercise production epoll with checked lock, descriptor and user-copy adapters."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from test_elf_loader import function

ROOT = Path(__file__).resolve().parents[1]


class EpollTests(unittest.TestCase):
    def test_callbacks_snapshots_signals_and_descriptor_pins(self):
        with tempfile.TemporaryDirectory(prefix="xj380-epoll-") as temporary:
            work = Path(temporary)
            header = (ROOT / "OpenXJ380/include/task/poll.h").read_text()
            (work / "poll_types.inc").write_text(re.sub(r"^#(?:include|pragma).*\n", "", header, flags=re.M))
            source = (ROOT / "OpenXJ380/kernel/syscall/sys.cpp").read_text()
            (work / "epoll.inc").write_text("\n".join(function(source, marker) for marker in (
                "static epoll_file_t *epoll_from_handle(", "static int epoll_poll_fd(",
                "sys_(epoll_ctl,", "sys_(epoll_wait,")))
            binary = work / "epoll"
            subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++17", "-O1", "-g", "-pthread",
                            "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I", str(work),
                            str(ROOT / "tests/epoll_harness.cpp"), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True, timeout=15)


if __name__ == "__main__":
    unittest.main()
