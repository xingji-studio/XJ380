# SPDX-License-Identifier: Apache-2.0
"""Run the staged libudev monitor against the production netlink dispatcher."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class UeventNetlinkTests(unittest.TestCase):
    def test_staged_libudev_can_construct_kwin_monitor(self):
        library = ROOT / 'Bf/xbps-root/usr/lib/libudev.so.1'
        if not library.is_file():
            self.skipTest('requires the prepared KDE libudev')
        strip = lambda code: re.sub(r'^#(?:include|define).*\n', '', code, flags=re.M)
        with tempfile.TemporaryDirectory(prefix='xj380-udev-monitor-') as temporary:
            work = Path(temporary)
            header = (ROOT / 'OpenXJ380/include/net/socket.h').read_text()
            types = []
            for name in ('socket_ifreq', 'socket_netinfo', 'socket_ipv4_config', 'socket_provider'):
                start = header.index('typedef struct ' + name + ' {')
                end = header.index('} ' + name + '_t;', start) + len('} ' + name + '_t;')
                types.append(header[start:end])
            (work / 'provider.inc').write_text('\n'.join(types))
            route = ROOT / 'OpenXJ380/driver/fs/vfs/rtnetlink.cpp'
            (work / 'route.inc').write_text(strip(route.read_text()))
            event = ROOT / 'OpenXJ380/driver/fs/vfs/uevent_netlink.cpp'
            (work / 'uevent.inc').write_text(strip(event.read_text()))
            source = (ROOT / 'OpenXJ380/driver/fs/vfs/socketfs.cpp').read_text()
            start = source.index('    if (domain == AF_NETLINK)', source.index('int socket_open('))
            end = source.index('    if (domain == AF_UNIX', start)
            (work / 'dispatch.inc').write_text(source[start:end])
            binary = work / 'monitor'
            subprocess.run([os.environ.get('CXX', 'clang++'), '-std=gnu++17', '-pthread', '-O1', '-g',
                            '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers',
                            '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-rdynamic',
                            '-I', str(work), str(ROOT / 'tests/uevent_netlink_harness.cpp'),
                            '-ldl', '-o', str(binary)], check=True)
            subprocess.run([str(binary), str(library.resolve())], check=True, timeout=30)


if __name__ == '__main__':
    unittest.main()
