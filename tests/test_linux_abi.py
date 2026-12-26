"""Exercise the production Linux ABI with checked adapters."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from linux_abi_test_support import without_includes, write_pid_identity
from test_elf_loader import function
from ninja_compile import compile_with_ninja

ROOT = Path(__file__).resolve().parents[1]


class LinuxAbiTests(unittest.TestCase):
    def test_memory_lock_and_scheduler_affinity_syscall_dispatch(self):
        expected = {
            "SYS_MLOCK": 149,
            "SYS_MUNLOCK": 150,
            "SYS_SCHED_SETAFFINITY": 203,
        }
        headers = (
            ROOT / "include/syscall/syscall.h",
            ROOT / "OpenXJ380/include/syscall/syscall.h",
        )
        dispatchers = (
            ROOT / "special/syscall.cpp",
            ROOT / "OpenXJ380/kernel/syscall/syscall.cpp",
        )
        for header_path in headers:
            header = header_path.read_text()
            for name, number in expected.items():
                self.assertIn(f"#define {name} {number}", header)
        for dispatcher_path in dispatchers:
            dispatcher = dispatcher_path.read_text()
            for name in expected:
                self.assertIn(f"case {name}:", dispatcher)

        sandbox = (ROOT / "OpenXJ380/kernel/syscall/sys.cpp").read_text()
        allowlist = sandbox[sandbox.index("bool linux_scoped_fs_syscall_allowed") :]
        for name in expected:
            self.assertIn(f"case {name}:", allowlist)

    def test_kde_timer_and_known_unsupported_syscalls_are_dispatched(self):
        expected = {"SYS_SHMGET": 29, "SYS_GETITIMER": 36, "SYS_SETITIMER": 38,
                    "SYS_TIMER_CREATE": 222, "SYS_IOPRIO_SET": 251}
        for prefix in (ROOT, ROOT / "OpenXJ380"):
            for header in ("include/syscall/syscall.h", "user/xapi/include/libsys.h"):
                text = (prefix / header).read_text()
                for name, nr in expected.items():
                    self.assertRegex(text, rf"(?m)^#define {name}\s+{nr}$")
        for source in ("special/syscall.cpp", "OpenXJ380/kernel/syscall/syscall.cpp"):
            text = (ROOT / source).read_text()
            for name in expected:
                cases = list(re.finditer(rf"(?m)^\s*case {name}:", text))
                self.assertEqual(len(cases), 2, source + ": " + name)
            self.assertRegex(text, r"case SYS_IOPRIO_SET:[^\n]*\n\s*regs->rax = uint64_t\(-ENOSYS\);")

    def test_ext4_file_flags_ioctl_contract(self):
        for header_path in (ROOT / "include/ioctl.h", ROOT / "OpenXJ380/include/ioctl.h"):
            header = header_path.read_text()
            self.assertIn("#define FS_IOC_GETFLAGS _IOR('f', 1, long)", header)
            self.assertIn("#define FS_IOC_SETFLAGS _IOW('f', 2, long)", header)
        syscall = (ROOT / "OpenXJ380/kernel/syscall/sys.cpp").read_text()
        self.assertIn("case FS_IOC_GETFLAGS:", syscall)
        self.assertIn("case FS_IOC_SETFLAGS:", syscall)
        vfs = (ROOT / "OpenXJ380/driver/fs/vfs/vfs.cpp").read_text()
        self.assertIn("options == FS_IOC_GETFLAGS ? IME_FILE_READ : IME_FILE_WRITE", vfs)
        ext4 = (ROOT / "OpenXJ380/driver/fs/ext4/ext4.cpp").read_text()
        self.assertIn("*static_cast<unsigned long *>(arg) = handle->inode.flags;", ext4)
        self.assertIn("uint32_t(requested) != handle->inode.flags", ext4)

    def test_wait_wake_lifetime_and_signal_context(self):
        with tempfile.TemporaryDirectory(prefix="xj380-linux-abi-") as temporary:
            work = Path(temporary)
            write_pid_identity(work)
            header = without_includes(ROOT / "OpenXJ380/include/syscall/signal.h")
            # System C++ threading headers may already declare POSIX macros;
            # the kernel's types/constants are tested in a separate namespace.
            macros = re.findall(r"^#define\s+(\w+)", header, re.M)
            header = "\n".join("#undef " + name for name in macros) + "\n" + header
            pcb = (ROOT / "OpenXJ380/include/task/pcb.h").read_text()
            first = pcb.index("typedef struct registers")
            interrupt_frame = pcb[first:pcb.index("} registers_t;", first) + len("} registers_t;")]
            exit_status = without_includes(ROOT / "OpenXJ380/include/task/exit_status.h")
            (work / "types.inc").write_text(
                without_includes(ROOT / "OpenXJ380/include/cpu/longm.h") + "\n" + interrupt_frame + "\n" +
                exit_status + header + "\n" +
                without_includes(ROOT / "OpenXJ380/include/cpu/fpu_layout.h") + "\n" +
                without_includes(ROOT / "OpenXJ380/include/cpu/fpu.h") + "\n" +
                without_includes(ROOT / "OpenXJ380/include/cpu/fpu_signal.h") + "\n" +
                without_includes(ROOT / "OpenXJ380/include/syscall/seccomp.h"))
            (work / "signals.inc").write_text(
                without_includes(ROOT / "OpenXJ380/kernel/cpu/fpu.cpp") + "\n" +
                without_includes(ROOT / "OpenXJ380/kernel/cpu/fpu_signal.cpp") + "\n" +
                without_includes(ROOT / "OpenXJ380/kernel/syscall/signal.cpp"))
            (work / "futex.inc").write_text(without_includes(ROOT / "OpenXJ380/kernel/task/futex.cpp"))
            source = (ROOT / "OpenXJ380/kernel/syscall/sys.cpp").read_text()
            proto = (ROOT / "OpenXJ380/include/proto.hpp").read_text()
            lazyalloc = (ROOT / "OpenXJ380/include/mm/lazyalloc.h").read_text()
            stack_size = re.search(r"^#define BIG_USER_STACK\b.*", proto, re.M).group()
            (work / "syscalls.inc").write_text("\n".join((
                function(source, "sys_(getcpu,"),
                function(source, "sys_(uname,"),
                function(source, "sys_(clone3,"),
                function(source, "static bool scheduler_query_is_current("),
                function(source, "static bool scheduler_affinity_target_exists(int tid)\n{"),
                function(source, "sys_(sched_getaffinity,"),
                function(source, "sys_(sched_setaffinity,"),
                function(source, "sys_(mlock,"),
                function(source, "sys_(munlock,"),
                function(lazyalloc, "class MmOperationScope") + ";",
                function(source, "static struct rlimit linux_data_limit_current("),
                stack_size,
                function(source, "sys_(prlimit64,"),
            )))
            executable = work / "linux-abi"
            compile_with_ninja(work, [os.environ.get("CXX", "clang++"), "-std=c++17", "-pthread", "-O1", "-g",
                            "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
                            "-DCONFIG_USER_STACK_SIZE=12582912",
                            "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-I", str(work),
                            str(ROOT / "tests/linux_abi_harness.cpp"), str(ROOT / "OpenXJ380/kernel/cpu/fpu_state.S"), "-o", str(executable)])
            for mode in ([], ['xsave'], ['xsave', 'avx']):
                subprocess.run([str(executable), *mode], check=True, timeout=20,
                               env={**os.environ, "ASAN_OPTIONS": os.environ.get(
                                    'XJ380_HARNESS_ASAN_OPTIONS', "detect_leaks=1:halt_on_error=1")})


if __name__ == "__main__":
    unittest.main()
