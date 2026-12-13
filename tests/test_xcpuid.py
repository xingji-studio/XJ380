"""Cross-compile the XAPI parser and exercise the actual handler cases on x86_64."""
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class CpuidTests(unittest.TestCase):
    def test_cpuid(self):
        abi = (ROOT / 'user/xapi/include/xcpuid.h').read_text()
        self.assertTrue((ROOT / 'include/xcpuid.h').read_text().startswith(abi))
        dispatcher = (ROOT / 'special/syscall.cpp').read_text()
        xtui = (ROOT / 'special/xtui.cpp').read_text()
        dispatch = dispatcher[dispatcher.index('    case XAPI_GET_CPU_FREQUENCY:'):dispatcher.index('    case XAPI_GET_VERSION:')]
        dispatch += dispatcher[dispatcher.index('    case XAPI_CPUID:'):dispatcher.index('    case XAPI_GET_TIME:')]
        freq = xtui[xtui.index('uint64_t do_xapi_GetCpuFrequencyMHz()'):xtui.index('uint64_t do_xapi_GetSystemStats(')]
        runner = []
        if platform.machine().lower() not in ('x86_64', 'amd64'):
            if not shutil.which('qemu-x86_64'):
                self.skipTest('requires qemu-x86_64 on non-x86_64 hosts')
            runner = ['qemu-x86_64', '-cpu', 'max']
        with tempfile.TemporaryDirectory(prefix='xj380-cpuid-') as tmp:
            work = Path(tmp)
            (work / 'dispatch.inc').write_text(dispatch)
            (work / 'frequency.inc').write_text(freq)
            exe = work / 'probe'
            subprocess.run(['clang++', '--target=x86_64-linux-gnu', '-std=c++11', '-O2', '-Wall',
                            '-ffreestanding', '-fno-exceptions', '-fno-rtti', '-fno-builtin', '-fno-stack-protector',
                            '-fshort-wchar', '-nostdinc', '-nostdlib', '-static', '-fuse-ld=lld', '-ffunction-sections',
                            '-fdata-sections', '-Wl,--gc-sections', '-Iuser/xapi/include', '-I', tmp,
                            'user/xapi/xcpuid.cpp', 'user/xapi/xtuiapi.cpp', 'tests/xcpuid_harness.cpp',
                            '-o', str(exe)], cwd=ROOT, check=True)
            exe.chmod(0o700)
            result = subprocess.run([*runner, str(exe)], timeout=20)
            self.assertEqual(result.returncode, 0, 'see CHECK at the corresponding harness line')


if __name__ == '__main__':
    unittest.main()
