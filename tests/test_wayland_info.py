# SPDX-License-Identifier: Apache-2.0
"""Run real wayland-info clients against the production portable wire server."""
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import tempfile
import unittest

from ninja_compile import compile_with_ninja


ROOT = Path(__file__).resolve().parents[1]


class WaylandInfoTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix="xj380-wayland-info-server-")
        cls.addClassCleanup(cls.temporary.cleanup)
        work = Path(cls.temporary.name)
        cls.server = work / "server"
        compile_with_ninja(work, [os.environ.get("CXX", "clang++"), "-std=c++17", "-O1", "-g",
                                 "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                                 "-fno-omit-frame-pointer", str(ROOT / "tests/wayland_info_server.cpp"),
                                 str(ROOT / "OpenXJ380/user/wayland/server.cpp"), "-o", str(cls.server)])

    def probe(self, command):
        host, client = socket.socketpair()
        server = subprocess.Popen([str(self.server), str(host.fileno())], pass_fds=(host.fileno(),),
                                  stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        host.close() # Only the server owns this endpoint; its exit must be observable by the client.
        try:
            environment = {**os.environ, "WAYLAND_SOCKET": str(client.fileno())}
            # The inherited endpoint must take precedence over any developer's display.
            environment.update(WAYLAND_DISPLAY="does-not-exist", XDG_RUNTIME_DIR="/does-not-exist")
            result = subprocess.run(command, env=environment, pass_fds=(client.fileno(),),
                                    capture_output=True, text=True, timeout=10)
        finally:
            host.close()
            client.close()
            try:
                output, error = server.communicate(timeout=5)
            except subprocess.TimeoutExpired:
                server.kill()
                server.communicate()
                self.fail("production registry server did not exit after client disconnect")
        self.assertEqual(server.returncode, 0, output + error)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        interfaces = set(re.findall(r"interface: '([^']+)'", result.stdout))
        self.assertTrue({"wl_compositor", "wl_subcompositor", "wl_shm", "wl_output", "xdg_wm_base",
                         "wp_single_pixel_buffer_manager_v1", "wp_viewporter"} <= interfaces,
                        result.stdout)
        print("production registry via " + Path(command[-1]).name + ": " + ", ".join(sorted(interfaces)))

    def test_host_wayland_info_can_enumerate_production_registry(self):
        program = shutil.which("wayland-info")
        if not program:
            self.skipTest("requires the host wayland-info command")
        self.probe([program])

    def test_prepared_xbps_wayland_info_can_enumerate_production_registry(self):
        root = ROOT / "Bf/xbps-root"
        program = root / "usr/bin/wayland-info"
        loader = root / "usr/lib/ld-linux-x86-64.so.2"
        if not program.is_file() or not loader.is_file():
            self.skipTest("requires the prepared XBPS wayland-utils and loader")
        # This is a host protocol baseline, not validation of XJ380's Linux ABI.
        self.probe([str(loader), "--library-path", str(root / "usr/lib"), str(program)])


if __name__ == "__main__":
    unittest.main()
