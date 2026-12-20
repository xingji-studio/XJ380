"""Test device discovery and NIC transfers on a private copy of a current ext4 vdisk."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

from run_native_ext4_qemu import ROOT, ninja_command, run

sys.path.insert(0, str(ROOT / "OpenXJ380/tools"))
from verify_disk_image import extract_partition, read_partitions
from make_disk_image import SECTOR_SIZE

NICS = {"e1000e": "8086:10d3", "pcnet": "1022:2000", "vmxnet3": "15ad:07b0"}


def prepare(source, work):
    # Use the same runtime and link order as the shipped viewer.
    obj, probe = work / "probe.o", work / "probe.elf"
    command = ninja_command("out/devices.elf.o")
    for flag, path in (("-c", ROOT / "tests/devices_runtime_probe.cpp"), ("-MF", work / "probe.d"), ("-o", obj)):
        command[command.index(flag) + 1] = str(path)
    run(*command, "-DDEVTEST_TCP", cwd=ROOT)
    command = ninja_command("out/devices.elf")
    command[command.index("out/devices.elf.o")] = str(obj)
    command[command.index("-o") + 1] = str(probe)
    run(*command, cwd=ROOT)

    disk, volume = work / "guest.img", work / "root.ext4"
    run("cp", "--sparse=always", source, disk)
    partition = read_partitions(disk)["root"]
    extract_partition(disk, partition, volume)
    # Never edit the source image. Only substitute the login process on this
    # clone so the actual staged kernel, modules and USB stack are exercised.
    login = "/apps/system/login/login.elf"
    for action in ("rm " + login, "write probe.elf " + login, "set_inode_field " + login + " mode 0100755"):
        run("debugfs", "-w", "-R", action, volume, cwd=work, capture_output=True)
    for file, expected in [(login, probe), ("/apps/system/devices/devices.elf", ROOT / "out/devices.elf")]:
        result = run("debugfs", "-R", "cat " + file, volume, capture_output=True)
        if result.stdout != expected.read_bytes():
            raise AssertionError(f"Missing or stale {file} in test disk")
    with disk.open("r+b") as dest, volume.open("rb") as src:
        dest.seek(partition[0] * SECTOR_SIZE)
        shutil.copyfileobj(src, dest, 4 << 20)
    volume.unlink()
    return disk


def boot(disk, work, nics, machine="q35"):
    label = machine + "-" + "-".join(nics)
    serial = work / (label + ".log")
    bridge = "pcie-root-port,id=rp1,chassis=2" if machine == "q35" else "pci-bridge,id=rp1,chassis_nr=2"
    command = ["qemu-system-x86_64", "-machine", machine, "-cpu", "max", "-m", "1024", "-smp", "2",
               "-bios", ROOT / "OVMF.fd", "-display", "none", "-monitor", "none", "-no-reboot",
               "-serial", "file:" + str(serial), "-drive", f"if=none,id=sys,format=raw,file={disk},snapshot=on",
               "-device", "ahci,id=ahci", "-device", "ide-hd,bus=ahci.0,drive=sys,bootindex=0",
               "-device", "qemu-xhci,id=xhci", "-device", "usb-kbd,bus=xhci.0", "-device", "usb-mouse,bus=xhci.0",
               "-device", bridge]
    for i, nic in enumerate(nics):
        bus = ",bus=rp1" if nic == "e1000e" else ""
        command += ["-netdev", f"user,id=n{i},restrict=on,guestfwd=tcp:10.0.2.100:9911-cmd:/bin/cat",
                    "-device", f"{nic},netdev=n{i}{bus}"]
    process = subprocess.Popen(command, env={**os.environ, "TMPDIR": str(work)})
    try:
        deadline = time.monotonic() + 120
        while time.monotonic() < deadline and process.poll() is None:
            content = serial.read_text(errors="replace") if serial.exists() else ""
            if any(marker in content for marker in ("DEVTEST TCP PASS", "DEVTEST TCP FAIL", "DEVTEST FAIL",
                                                     "Page fault virtual address", "panic")):
                break
            time.sleep(0.5)
    finally:
        if process.poll() is None:
            process.terminate()
        process.wait(timeout=10)
    log = serial.read_text(errors="replace")
    record = r"PCI ([\da-f:.]+ [\da-f:]+ class=[\da-f]{6})"
    kernel = re.findall("^" + record, log, re.MULTILINE)
    userspace = re.findall("DEVTEST " + record, log)
    method = "ECAM" if machine == "q35" else "legacy"
    ok = (f"PCI: {method} scan" in log and kernel == userspace and len(kernel) == len(set(kernel))
          and any("class=060400" in row for row in kernel)
          and log.count("DEVTEST device kind=5 ") >= 2 and log.count("DEVTEST device kind=6 ") == len(nics)
          and "DEVTEST device kind=2 " in log and "DEVTEST PASS" in log and "dhcp lease" in log
          and "DEVTEST TCP PASS" in log and all(any(NICS[n] in row for row in kernel) for n in nics))
    if "e1000e" in nics:
        ok = ok and any("0000:01:00.0 8086:10d3" in row for row in userspace)
    if not ok:
        raise AssertionError(f"{label} failed\n{log[-5000:]}")
    print(f"{label} passed, {len(userspace)} PCI functions, USB, DHCP and 512 KiB TCP echo", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, default=ROOT / "XJ380.img")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="xj380-devices-") as directory:
        work = Path(directory)
        disk = prepare(args.image, work)
        for nic in NICS:
            boot(disk, work, [nic])
        boot(disk, work, list(NICS))
        boot(disk, work, list(NICS), machine="pc")


if __name__ == "__main__":
    main()
