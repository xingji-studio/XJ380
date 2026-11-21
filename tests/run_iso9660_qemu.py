# SPDX-License-Identifier: Apache-2.0
"""Test the real VFS driver on disposable IDE and AHCI optical media.

The production kernel/image are read-only inputs. A separate probe kernel is
linked, injected into a boot-image copy, and exercised against read-only ISOs.
"""
import argparse
import hashlib
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

from run_native_ext4_qemu import ROOT, ninja_command, run
from run_ntfs_qemu import boot_kernel


def sha(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while chunk := stream.read(1024 * 1024):
            digest.update(chunk)
    return digest.hexdigest()


def fixtures(work):
    path = ROOT / "OpenXJ380/tests/test_iso9660.py"
    spec = importlib.util.spec_from_file_location("iso_fixture", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    result = []
    for name, joliet in (("plain", False), ("joliet", True), ("malformed", False)):
        data, offsets, _ = module.fixture(joliet=joliet)
        if name == "malformed":
            data[offsets[0]] = 1
        image = work / (name + ".iso")
        image.write_bytes(data)
        result.append(image)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--boot-image", type=Path, default=ROOT / "XJ380.img")
    parser.add_argument("--transport", choices=("ahci", "ide", "both"), default="both")
    options = parser.parse_args()
    for name in ("qemu-system-x86_64", "mcopy", "debugfs"):
        if not shutil.which(name):
            raise SystemExit("missing separate host tool: " + name)
    work = Path(tempfile.mkdtemp(prefix="xj380-iso9660-qemu-"))
    print("ISO9660 QEMU artifacts:", work, flush=True)
    with (work / "build.log").open("w") as log:
        run(ROOT / "ninja", "-f", "build.ninja", "out/kernel.krl", "-j8", cwd=ROOT,
            stdout=log, stderr=subprocess.STDOUT)
    compile_command = ninja_command("out/special/main.o")
    for flag, value in (("-c", ROOT / "tests/iso9660_kernel_probe.cpp"),
                        ("-o", work / "probe.o"), ("-MF", work / "probe.d")):
        compile_command[compile_command.index(flag) + 1] = str(value)
    run(*compile_command, cwd=ROOT)
    link_command = ninja_command("out/kernel.krl")
    link_command[link_command.index("-o") + 1] = str(work / "kernel.krl")
    run(*link_command, "--wrap=_Z10mount_rootv", "--wrap=_Z9vfs_writeP8vfs_nodePvmm", work / "probe.o", cwd=ROOT)
    boot = work / "boot.img"
    run("cp", "--reflink=auto", "--sparse=always", options.boot_image, boot)
    boot_kernel(boot, work, work / "kernel.krl")
    media = fixtures(work)
    original = [sha(image) for image in media]
    transports = ("ahci", "ide") if options.transport == "both" else (options.transport,)
    for transport in transports:
        serial = work / (transport + "-serial.log")
        command = ["qemu-system-x86_64", "-machine", "q35", "-cpu", "max",
                   "-m", "4096", "-smp", "4", "-bios", str(ROOT / "OVMF.fd"), "-display", "none",
                   "-monitor", "stdio", "-serial", "file:" + str(serial), "-no-reboot", "-no-shutdown",
                   "-drive", f"if=none,id=boot,format=raw,file={boot}", "-device", "ahci,id=ahci",
                   "-device", "ide-hd,bus=ahci.0,drive=boot,bootindex=0",
                   "-netdev", "user,id=net0", "-device", "e1000,netdev=net0",
                   "-audiodev", "driver=none,id=snd0", "-device", "ich9-intel-hda",
                   "-device", "hda-output,audiodev=snd0"]
        if transport == "ide":
            command += ["-device", "piix3-ide,id=legacyide"]
        for index, image in enumerate(media):
            bus = f"ahci.{index + 1}" if transport == "ahci" else f"legacyide.{index // 2},unit={index % 2}"
            command += ["-drive", f"if=none,id=optical{index},format=raw,media=cdrom,readonly=on,file={image}",
                        "-device", f"ide-cd,bus={bus},drive=optical{index}"]
        with (work / (transport + "-qemu.log")).open("w") as log:
            process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=log, stderr=log,
                                       cwd=ROOT, env={**os.environ, "TMPDIR": str(work)}, text=True)
            try:
                started = time.monotonic()
                entered = False
                while time.monotonic() - started < 180 and process.poll() is None:
                    content = serial.read_text(errors="replace") if serial.exists() else ""
                    if "ISO9660_TEST FAIL" in content or "ISO9660_TEST DONE FAIL" in content:
                        raise AssertionError(content[-18000:])
                    if "ISO9660_TEST DONE PASS" in content and "Creating User Process. Process Name: login" in content:
                        print(transport + ": " + "\n".join(line for line in content.splitlines()
                                                           if "ISO9660_TEST" in line), flush=True)
                        print(transport + ": normal login process started", flush=True)
                        break
                    if not entered and time.monotonic() - started > 10:
                        process.stdin.write("sendkey ret\n")
                        process.stdin.flush()
                        entered = True
                    time.sleep(0.1)
                else:
                    raise AssertionError("ISO9660 probe did not complete: " + str(serial) + "\n" +
                                         (work / (transport + "-qemu.log")).read_text(errors="replace")[-2000:])
            finally:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)
        assert [sha(image) for image in media] == original, "read-only source media changed"
    print("ISO9660 QEMU PASS: optical VFS, read-only enforcement, teardown, zero media writes", flush=True)


if __name__ == "__main__":
    main()
