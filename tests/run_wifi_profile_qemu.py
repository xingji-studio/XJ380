#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check Wi-Fi profile save, cold-boot readback, removal, and FAT refusal."""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

from run_bound_root_qemu import ROOT_TYPE, copy_range, gpt
from run_native_ext4_qemu import ROOT, ninja_command, run


def build_test_kernel(work):
    command = ninja_command("out/special/main.o")
    command[command.index("-c") + 1] = str(ROOT / "tests/wifi_profile_kernel_probe.cpp")
    command[command.index("-o") + 1] = str(work / "probe.o")
    command[command.index("-MF") + 1] = str(work / "probe.d")
    run(*command, cwd=ROOT)
    command = ninja_command("out/kernel.krl")
    command[command.index("-o") + 1] = str(work / "kernel.krl")
    run(*command, "--wrap=_Z10mount_rootv", work / "probe.o", cwd=ROOT)


def make_disk(work, source, filesystem):
    stage = work / (filesystem + "-stage")
    run("cp", "-a", "--reflink=auto", "--", source, stage)
    shutil.copyfile(work / "kernel.krl", stage / "system/kernel.krl")
    profiles = stage / "config/network"
    if profiles.exists():
        # Use empty fixtures. The guest must create the directory on ext4
        # and leave it absent on FAT32.
        profiles.rmdir()
    disk = work / (filesystem + ".img")
    run("python3", ROOT / "OpenXJ380/tools/make_disk_image.py", "--root", stage, "--image", disk, "--fs", filesystem)
    shutil.rmtree(stage)
    return disk


def boot(work, disk, phase):
    serial = work / (phase + ".log")
    command = [
        "qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-m", "1024", "-smp", "4",
        "-bios", str(ROOT / "OVMF.fd"), "-display", "none", "-monitor", "stdio", "-no-reboot",
        "-serial", "file:" + str(serial), "-nic", "none",
        "-drive", f"if=none,id=system,format=raw,file={disk},cache=writeback",
        "-device", "ahci,id=ahci", "-device", "ide-hd,bus=ahci.0,drive=system,bootindex=0",
    ]
    with (work / (phase + "-qemu.log")).open("w") as output:
        process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=output, stderr=output,
                                   text=True, cwd=ROOT)
        start = time.monotonic()
        entered = False
        try:
            while process.poll() is None and time.monotonic() - start < 90:
                content = serial.read_text(errors="replace") if serial.exists() else ""
                assert "WIFI_PROFILE_PROBE FAIL" not in content and "Page fault virtual address (cr2)" not in content, serial
                if not entered and time.monotonic() - start > 8:
                    process.stdin.write("sendkey ret\n")
                    process.stdin.flush()
                    entered = True
                time.sleep(0.15)
            assert process.poll() == 0, serial
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=5)
    content = serial.read_text(errors="replace")
    assert f"WIFI_PROFILE_PROBE PASS phase={phase} result=0" in content, serial
    if phase != "fat32-reject":
        assert "Mount bound ext4 root OK" in content, serial
        assert "EXT4: power cleanup failed" not in content, serial
    print(f"{phase}: PASS ({serial})", flush=True)


def verify_ext4(work, disk, saved):
    _, partitions = gpt(disk)
    root = next(entry for entry in partitions if entry["type"] == ROOT_TYPE)
    partition = work / "root.img"
    copy_range(disk, partition, root["offset"], root["size"])
    with partition.open("rb") as stream:
        stream.seek(1024 + 0x60)
        assert not int.from_bytes(stream.read(4), "little") & 4, "unexpected journal recovery flag"
    run("e2fsck", "-fn", partition, stdout=subprocess.DEVNULL)
    info = run("debugfs", "-R", "stat /config/network/wifi.conf", partition, capture_output=True, text=True)
    contents = run("debugfs", "-R", "ls -p /config/network", partition, capture_output=True, text=True)
    assert ".wifi-profile-" not in contents.stdout
    if saved:
        assert "Mode:  0600" in info.stdout and "Type: regular" in info.stdout
    else:
        assert "File not found" in info.stderr
    partition.unlink()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ext4-stage", required=True, type=Path)
    parser.add_argument("--fat32-stage", required=True, type=Path)
    args = parser.parse_args()
    work = Path(tempfile.mkdtemp(prefix="xj380-wifi-profile-qemu-"))
    print("Wi-Fi persistence workspace:", work, flush=True)
    build_test_kernel(work)
    ext4 = make_disk(work, args.ext4_stage, "ext4")
    boot(work, ext4, "ext4-save")
    verify_ext4(work, ext4, saved=True)
    boot(work, ext4, "cold-boot-read-forget")
    verify_ext4(work, ext4, saved=False)
    fat32 = make_disk(work, args.fat32_stage, "fat32")
    boot(work, fat32, "fat32-reject")
    inspected = subprocess.run(["mdir", "-i", f"{fat32}@@1048576", "::/config/network"],
                               capture_output=True, text=True)
    assert inspected.returncode and "not found" in inspected.stderr.lower(), inspected.stderr


if __name__ == "__main__":
    main()
