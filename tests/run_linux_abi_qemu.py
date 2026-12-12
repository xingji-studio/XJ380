# SPDX-License-Identifier: Apache-2.0
"""Run the Linux detector ELF using a disposable image and production kernel."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import time
from guest_ext4 import GuestExt4

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools.build_guard import require_unlocked


def run(*arguments, **options):
    subprocess.run([str(argument) for argument in arguments], check=True, cwd=ROOT, **options)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifact-dir", type=Path, required=True, help="new, disposable output directory")
    parser.add_argument("--smp", type=int, choices=(1, 4), default=4)
    parser.add_argument("--timeout", type=int, default=180)
    parser.add_argument("--cc", default="clang", help="static Linux C compiler")
    parser.add_argument("--cpu", default="max", help="QEMU CPU model (max enables AVX; qemu64 tests legacy fallback)")
    parser.add_argument("--full-fs", action="store_true", help="run all 88 filesystem probes; default is eight changed contracts")
    parser.add_argument("--avx", action="store_true", help="run the raw Linux YMM/context probe instead of filesystem probes")
    parser.add_argument("--expect-no-avx", action="store_true", help="require the AVX probe to skip on a legacy CPU")
    options = parser.parse_args()
    require_unlocked(ROOT)
    work = options.artifact_dir.resolve()
    work.mkdir(parents=True, exist_ok=False)
    stage = work / "stage"
    stage.mkdir()
    run("sh", "tools/stage_image_base.sh", stage)
    for source, destination in (("out/BOOTX64.efi", "EFI/BOOT/BOOTX64.EFI"),
                                 ("out/kernel.krl", "system/kernel.krl"),
                                 ("resources/activept.cfk", "system/activept.cfk")):
        shutil.copy2(ROOT / source, stage / destination)
    modules = stage / "system/mod"
    modules.mkdir(parents=True, exist_ok=True)
    for source in (ROOT / "out").glob("*.sys"):
        shutil.copy2(source, modules / source.name)
    probe = stage / "apps/abi"
    probe.mkdir(parents=True)
    if options.avx:
        run("clang", "-nostdlib", "-static", "-Wl,-e,_start", "-Wl,--build-id=none",
            ROOT / "tests/linux_avx_roundtrip.S", "-o", probe / "detector")
        binary = bytearray((probe / "detector").read_bytes())
        binary[7] = 3  # GNU/Linux OSABI for a static ELF without a libc note.
        (probe / "detector").write_bytes(binary)
    else:
        run(options.cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-static",
            "-idirafter", "/usr/include",
            ROOT / "linux_abi_detector.c", "-o", probe / "detector")
    table = (ROOT / "tests/fixtures/linux_abi_fs_x86_64.txt").read_text().splitlines()
    selected = {"lseek", "ftruncate", "fsync", "fdatasync", "fadvise64", "sync_file_range", "renameat2", "getcwd"}
    (probe / "syscalls.txt").write_text("\n".join(
        [table[0]] + [row for row in table[1:] if options.full_fs or row.split()[1] in selected]) + "\n")
    run("clang++", "-std=c++17", "-O2", "-ffreestanding", "-fno-builtin", "-fno-pie",
        "-fno-stack-protector", "-fno-exceptions", "-fno-rtti", "-mno-red-zone", "-mstackrealign", "-nostdinc",
        "-I", ROOT / "user/xapi/include", "-Wall", "-Wextra", "-Werror", "-c",
        ROOT / "tests/linux_abi_detector_launch.cpp", "-o", work / "launch.o")
    login = stage / "apps/system/login/login.elf"
    login.parent.mkdir(parents=True, exist_ok=True)
    run("ld", "-Ttext=0x400000", "-e", "_start", "--build-id=none", "-z", "noexecstack",
        work / "launch.o", "-o", login)
    image = work / "system.img"
    run(sys.executable, ROOT / "OpenXJ380/tools/make_disk_image.py", "--root", stage,
        "--image", image, "--fs", "ext4", "--size-mib", "512", "--esp-mib", "64", "--sudo", "")
    command = ["qemu-system-x86_64", "-machine", "q35", "-accel", "tcg", "-cpu", options.cpu,
               "-m", "2048", "-smp", str(options.smp), "-bios", str(ROOT / "OVMF.fd"),
               "-display", "none", "-monitor", "none", "-no-reboot", "-serial", "file:" + str(work / "serial.log"),
               "-nic", "none", "-drive", f"if=none,id=system,format=raw,file={image},cache=writeback",
               "-device", "ahci,id=ahci", "-device", "ide-hd,bus=ahci.0,drive=system,bootindex=0"]
    (work / "command.json").write_text(json.dumps(command, indent=2) + "\n")
    with (work / "qemu.log").open("wb") as output:
        process = subprocess.Popen(command, stdout=output, stderr=subprocess.STDOUT, cwd=ROOT)
        try:
            deadline = time.monotonic() + options.timeout
            while time.monotonic() < deadline:
                serial = (work / "serial.log").read_text(errors="replace") if (work / "serial.log").exists() else ""
                if "LINUX_ABI_LAUNCH FAIL" in serial and not options.avx:
                    raise RuntimeError("guest launcher failed; inspect " + str(work / "serial.log"))
                if "WSOD HALTED" in serial or "Kernel Panic" in serial:
                    raise RuntimeError("guest kernel halted; inspect " + str(work / "serial.log"))
                if "LINUX_ABI_LAUNCH DONE" in serial or (options.avx and "LINUX_ABI_JSON_END" in serial):
                    # Kernel/reaper logs may interleave with serial fragments.
                    # The launcher flushes the actual result before completion.
                    with GuestExt4(image) as guest:
                        raw = guest.read_file("/apps/abi/report.json", 512 * 1024)
                    report = json.loads(raw)
                    if options.avx:
                        report["evidence"] = {"smp": options.smp, "cpu": options.cpu,
                            "kernel_sha256": hashlib.sha256((stage / "system/kernel.krl").read_bytes()).hexdigest(),
                            "probe_sha256": hashlib.sha256((probe / "detector").read_bytes()).hexdigest(),
                            "termination": "host stopped QEMU; no clean guest shutdown claim"}
                        (work / "report.json").write_text(json.dumps(report, indent=2) + "\n")
                        print(json.dumps(report), flush=True)
                        if report.get("result") != ("SKIP" if options.expect_no_avx else "PASS"):
                            raise RuntimeError("AVX probe did not produce the expected result")
                        return
                    entries = report["syscalls"]["entries"]
                    actual = {row["name"] for row in entries}
                    expected = {row.split()[1] for row in (probe / "syscalls.txt").read_text().splitlines()[1:]}
                    if actual != expected or len(entries) != len(expected):
                        raise RuntimeError("guest report has missing or duplicate probes")
                    report["evidence"] = {"smp": options.smp, "detector_sha256": hashlib.sha256(
                        (probe / "detector").read_bytes()).hexdigest(), "kernel_sha256": hashlib.sha256(
                        (stage / "system/kernel.krl").read_bytes()).hexdigest(),
                        "syscalls_sha256": hashlib.sha256((probe / "syscalls.txt").read_bytes()).hexdigest(),
                        "termination": "host terminated QEMU after report; no clean guest shutdown claim"}
                    (work / "report.json").write_text(json.dumps(report, indent=2) + "\n")
                    summary = report["syscalls"]["summary"]
                    print(json.dumps(summary, ensure_ascii=False), flush=True)
                    if not options.full_fs and any(row["probe"] != "passed" for row in entries):
                        raise RuntimeError("changed file contracts did not all pass")
                    return
                if process.poll() is not None:
                    raise RuntimeError("QEMU exited before detector completed")
                time.sleep(0.25)
            raise TimeoutError("guest detector timeout; inspect " + str(work / "serial.log"))
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()


if __name__ == "__main__":
    main()
