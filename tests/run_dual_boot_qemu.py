#!/usr/bin/env python3
"""Exercise the real XJ380 installer with temporary, local QEMU disks only."""
from pathlib import Path
import argparse
import contextlib
import hashlib
import json
import re
import secrets
import shutil
import struct
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
DUAL = ROOT / "out/dual"
MIB = 1 << 20
SECTORS = 4 * 1024 * 2048
GUARD = 2048
FIRST = GUARD + 32768
END = SECTORS - 2048
ESP = 100 * 2048
SIG = 0x6712b03d


def digest(path, first=0, count=None):
    result = hashlib.sha256()
    with path.open("rb") as f:
        f.seek(first * 512)
        left = (path.stat().st_size - f.tell()) if count is None else count * 512
        while left:
            block = f.read(min(MIB, left))
            assert block
            result.update(block)
            left -= len(block)
    return result.hexdigest()


def sector(disk, lba):
    with disk.open("rb") as f:
        f.seek(lba * 512)
        return f.read(512)


def seed(disk, scheme):
    with disk.open("xb") as f:
        f.truncate(SECTORS * 512)
    if scheme == "blank":
        return None
    if scheme == "gpt":
        subprocess.run(["sgdisk", "-o", f"-n1:{GUARD}:{FIRST - 1}", "-t1:0700", "-c1:protected",
                        f"-n3:{FIRST}:{END - 1}", "-t3:8300", "-c3:chosen", str(disk)], check=True)
    else:
        with disk.open("r+b") as f:
            f.seek(440)
            f.write(struct.pack("<I", SIG))
            for slot, kind, start, end in ((1, 7, GUARD, FIRST), (3, 0x83, FIRST, END)):
                f.seek(446 + 16 * (slot - 1))
                f.write(struct.pack("<B3xB3xII", 0, kind, start, end - start))
            f.seek(510)
            f.write(b"\x55\xaa")
    with disk.open("r+b") as f:
        f.seek(GUARD * 512)
        f.write(bytes(range(256)) * ((FIRST - GUARD) * 2))
        f.seek(END * 512)
        f.write(b"XJ380 boundary canary")
    return protected(disk, scheme)


def protected(disk, scheme):
    if scheme == "gpt":
        slot = sector(disk, 2)[:128]
        signature = sector(disk, 1)[56:72]
    else:
        slot = sector(disk, 0)[446:462]
        signature = sector(disk, 0)[440:446]
    # Cover every non-metadata sector outside the chosen interval, including
    # both alignment gaps. The synthetic GPT uses two 128-entry tables.
    start, end = (34, SECTORS - 33) if scheme == "gpt" else (1, SECTORS)
    return dict(identity=signature.hex(), first_entry=slot.hex(),
                before_target=digest(disk, start, FIRST - start), after_target=digest(disk, END, end - END))


def overlay(base, dst):
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", str(base), str(dst)], check=True)
    return dst


class Guest:
    def __init__(self, args, case, scratch, firmware, installed=False, other=None):
        self.case = case
        self.release = args.release
        case.mkdir()
        self.log = scratch / (case.name + ".log")
        print("Guest log", self.log, flush=True)
        ide = args.bus == "ide"
        cpu = "qemu64,-rdseed,-rdrand" if args.legacy_cpu else "max"
        if args.no_1g:
            cpu += ",pdpe1gb=off"
        cmd = ["qemu-system-x86_64", "-machine", "pc" if ide else "q35", "-cpu", cpu, "-accel", "tcg",
               "-m", "3072", "-smp", "4",
               "-nic", "none", "-no-reboot", "-vga", "std", "-display", "none", "-monitor", "none", "-qmp", "stdio",
               "-serial", "file:" + str(self.log)]
        if not args.legacy_cpu:
            cmd += ["-object", "rng-builtin,id=rng0", "-device", "virtio-rng-pci,rng=rng0"]
        if not ide:
            cmd += ["-device", "ahci,id=hba"]
        optical_bus = "ide.1" if ide else "hba.0"
        if firmware == "uefi":
            flash = scratch / "firmware.fd"
            if not flash.exists():
                shutil.copyfile(ROOT / "OVMF.fd", flash)
            cmd += ["-drive", f"if=pflash,format=raw,file={flash}"]
        elif args.bus == "nvme":
            # SeaBIOS 1.17 cannot expose an EDD disk for a controller
            # above 4 GiB. Use the same BAR policy for install and reboot.
            cmd += ["-fw_cfg", "name=opt/org.seabios/pci64,string=0"]
        if not installed:
            if args.transport == "usb":
                image = overlay(args.iso, scratch / "source.qcow2")
                if args.usb_mib:
                    # Leave the source GPT and ISO extents exactly as mastered,
                    # like a raw image write to a larger flash drive.
                    subprocess.run(["qemu-img", "resize", "-q", "-f", "qcow2", image,
                                    str(args.usb_mib * MIB)], check=True)
                cmd += ["-drive", f"format=qcow2,if=none,id=source,file={image}", "-device", "qemu-xhci,id=xhci",
                        "-device", "usb-storage,bus=xhci.0,port=1,drive=source,bootindex=0"]
            else:
                cmd += ["-drive", f"format=raw,media=cdrom,readonly=on,if=none,id=source,file={args.iso}",
                        "-device", f"ide-cd,bus={optical_bus},drive=source,bootindex=0"]
        if other:
            cmd += ["-drive", f"format=raw,if=none,id=other,file={other}",
                    "-device", f"ide-hd,bus={optical_bus},drive=other"]
        port = "hba.1"
        if args.second_disk:
            # A second writable disk precedes the target in native enumeration.
            spare = scratch / "first.img"
            if installed:
                spare = overlay(spare, scratch / (case.name + "-first.qcow2"))
            cmd += ["-drive", f"format={'qcow2' if installed else 'raw'},if=none,id=first,file={spare}",
                    "-device", "ide-hd,bus=hba.1,drive=first"]
            port = "hba.2"
        disk = scratch / "target.img"
        if installed:
            disk = overlay(disk, scratch / (case.name + ".qcow2"))
        target = {"ahci": f"ide-hd,bus={port},drive=target", "ide": "ide-hd,bus=ide.0,drive=target",
                  "nvme": "nvme,drive=target,serial=XJ380-DUAL"}[args.bus]
        if installed:
            target += ",bootindex=0"
        cmd += ["-drive", f"format={'qcow2' if installed else 'raw'},if=none,id=target,file={disk}", "-device", target]
        with (case / "qemu.log").open("x") as errors:
            self.vm = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=errors, text=True)
        assert "QMP" in json.loads(self.vm.stdout.readline())
        self.call("qmp_capabilities")

    def call(self, command, **args):
        self.vm.stdin.write(json.dumps({"execute": command, "arguments": args}) + "\n")
        self.vm.stdin.flush()
        while True:
            data = json.loads(self.vm.stdout.readline())
            if "event" in data:
                continue
            assert "return" in data, data
            return data["return"]

    def stop(self):
        if self.vm.poll() is None:
            with contextlib.suppress(BrokenPipeError, ValueError):
                self.call("quit")
            self.vm.wait(timeout=15)
        shutil.copyfile(self.log, self.case / "serial.log")

    def key(self, key):
        self.call("human-monitor-command", **{"command-line": "sendkey " + key})
        time.sleep(0.9)

    def screen(self, name):
        self.call("screendump", filename=str(self.case / (name + ".png")), format="png")

    def text(self):
        return self.log.read_text(errors="replace")

    def wait(self, marker, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            assert self.vm.poll() is None, "unexpected QEMU exit"
            data = self.text()
            if re.search(marker, data):
                return data
            if re.search(r"BIOS: (?:bad |invalid |EDD read failed)|Kernel panic|WSOD HALTED", data):
                break
            time.sleep(0.3)
        self.screen("timeout")
        raise RuntimeError(f"expected {marker!r} in {self.log}")

    def frame(self):
        screen = self.log.with_suffix(".ppm")
        self.call("screendump", filename=str(screen))
        frame = screen.read_bytes()
        match = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", frame)
        assert match
        width, height = map(int, match.groups())
        pixels = frame[match.end():]
        assert len(pixels) == width * height * 3
        return width, height, pixels

    def wait_ui(self, scene):
        # Release kernels deliberately switch off the debug UART. Check the
        # actual selected row or the three first-login fields and submit button.
        deadline = time.monotonic() + 120
        while time.monotonic() < deadline:
            width, height, pixels = self.frame()

            def row(y):
                return pixels[y * width * 3:(y + 1) * width * 3]

            if width >= 640 and height >= 480:
                if scene == "partitions":
                    if (row(80).count(b"\x0f\x5f\xb8") > width // 2 and
                            row(163).count(b"\xd7\xea\xff") > width // 2):
                        return self.text()
                elif (all(row(y).count(b"\xff\xff\xff") >= 270 for y in (148, 198, 248)) and
                      row(298).count(b"\x00\xa2\xe8") >= 120 and
                      row(136).count(b"\x00\xa2\xe8") >= 270):
                    return self.text()
            time.sleep(1)
        self.screen("timeout")
        raise RuntimeError(f"{scene} did not appear in {self.case}")

    def wait_success(self, timeout, operation=None):
        until = time.monotonic() + timeout
        last = None
        while time.monotonic() < until:
            state = self.call("query-status")
            if not state["running"]:
                self.screen("paused")
                raise RuntimeError(f"VM paused during installation: {state['status']}")
            log = self.text()
            phases = re.findall(r"FACTORY: [^\n]+", log)
            if phases and phases[-1] != last:
                last = phases[-1]
                print(last, flush=True)
            width, height, pixels = self.frame()
            title = b"".join(pixels[(y * width + 40) * 3:(y * width + width - 40) * 3]
                             for y in range(145, 190))
            if title.count(b"\xd6\x45\x45") >= 12:
                self.screen("error")
                raise AssertionError("installer reports an error")
            green = b"\x1e\xad\x63"
            full = pixels[212 * width * 3:213 * width * 3].count(green) >= width - 100
            if title.count(green) >= 12 and full and (operation or self.release or "FACTORY: phase=12 " in log):
                self.screen(operation or "success")
                return width, height
            time.sleep(3)
        self.screen("timeout")
        raise RuntimeError(f"installation timed out, inspect {self.case}")


def click(guest, x, y):
    # PS/2 uses relative movement. Start at the top-left corner.
    def monitor(command):
        guest.call("human-monitor-command", **{"command-line": command})

    monitor("mouse_button 0")
    for _ in range(32):
        monitor("mouse_move -100 -100")
        time.sleep(0.02)
    while x or y:
        dx, dy = min(x, 32), min(y, 32)
        monitor(f"mouse_move {dx} {dy}")
        x, y = x - dx, y - dy
        time.sleep(0.02)
    time.sleep(0.3)
    monitor("mouse_button 1")
    time.sleep(0.2)
    monitor("mouse_button 0")


def partitions_button(guest, size):
    before = guest.text().count("installer: partition layout")
    click(guest, size[0] - 311, size[1] - 40)
    if guest.release:
        guest.wait_ui("partitions")
        return
    until = time.monotonic() + 12
    while guest.text().count("installer: partition layout") == before:
        if time.monotonic() > until:
            guest.screen("return-failed")
            raise AssertionError("partition list did not refresh")
        time.sleep(0.2)
    time.sleep(1)


def edit_mbr(guest, disk):
    # Exercise the actual service, GUI, formatters, slot selection and refresh.
    # Partition 1 and the tail of the disk are canaries checked after exit.
    for name, cycles, kind in (("ext4", 0, 0x83), ("fat32", 3, 0x0c), ("exfat", 1, 7), ("ntfs", 2, 7)):
        guest.key("f6")
        for _ in range(cycles):
            guest.key("f6")
        guest.key("f8")
        size = guest.wait_success(120, name)
        entry = sector(disk, 0)[478:494]
        assert entry[4] == kind and struct.unpack_from("<II", entry, 8) == (FIRST, END - FIRST)
        first = sector(disk, FIRST)
        if name == "ext4":
            assert sector(disk, FIRST + 2)[56:58] == b"\x53\xef"
        elif name == "fat32":
            assert first[82:90] == b"FAT32   "
        else:
            assert first[3:11] == name.upper().encode().ljust(8)
        print("Guest formatted partition 3 as", name, flush=True)
        partitions_button(guest, size)
        guest.key("down")
    guest.key("delete")
    guest.key("f8")
    size = guest.wait_success(60, "delete")
    assert not any(sector(disk, 0)[478:494])
    partitions_button(guest, size)
    guest.key("down")
    guest.key("f3")
    for digit in "128":
        guest.key(digit)
    guest.key("f8")
    guest.wait_success(60, "create")
    entry = sector(disk, 0)[462:478]
    assert entry[4] == 0x83 and struct.unpack_from("<II", entry, 8) == (FIRST, 128 * 2048)
    print("Guest deleted partition 3 and created 128 MiB partition 2", flush=True)


def install(args, work, scratch):
    guest = Guest(args, work / "install", scratch, args.firmware)
    try:
        code = {"blank": 1, "mbr": 2, "gpt": 3}[args.scheme]
        if args.release:
            guest.wait_ui("partitions")
        else:
            log = guest.wait(rf"installer: partition layout handle=\d+ scheme={code} rows=[1-9]\d* result=0", 120)
            assert "installer: root publication result=0" in log
            if args.firmware == "bios":
                assert "BIOS: physical installer source result=0" in log
        time.sleep(2)
        guest.screen("home")
        guest.key("f2")
        if args.second_disk:
            guest.key("down")  # The first disk has one unallocated row.
        if args.scheme != "blank":
            guest.key("down")
        if args.firmware == "uefi" and args.scheme != "mbr" and not args.native:
            guest.key("f4")
        guest.screen("selection")
        print("Live installer detected target and source", flush=True)
        if args.probe_only:
            return
        if args.tools:
            return edit_mbr(guest, scratch / "target.img")
        guest.key("ret")
        guest.screen("review")
        guest.key("f8")
        # TCG must emulate all the PIO transfers during source preflight,
        # import and durable readback on an i440FX IDE guest.
        guest.wait_success(3600 if args.bus == "ide" else 600)
        # A key may be missed while the final frame and job state are
        # being published. Repeat only the power key on a verified result.
        time.sleep(1)
        for attempt in range(3):
            if guest.vm.poll() is not None:
                break
            guest.key("f12")
            try:
                guest.vm.wait(timeout=12)
                break
            except subprocess.TimeoutExpired:
                guest.screen(f"power-{attempt}")
        assert guest.vm.wait(timeout=15) == 0
    finally:
        guest.stop()


def check_filesystems(disk, boot, root, work, scratch):
    # Both tools operate on private, sparse copies after guest shutdown.
    # Never use a loop device or let a host repair change the boot test.
    for name, part, command in (("fat", boot, ["fsck.fat", "-n"]), ("ext4", root, ["e2fsck", "-fn"])):
        # Allow for a fully allocated partition. A small tmpfs shared with
        # QEMU may otherwise fill up while dd is constructing the check copy.
        reserve = part["size"] * 512 + 64 * MIB
        folder = scratch
        if shutil.disk_usage(scratch).free < reserve <= shutil.disk_usage(work).free:
            folder = work
        with tempfile.NamedTemporaryFile(dir=folder, suffix=".img") as copy:
            subprocess.run(["dd", f"if={disk}", f"of={copy.name}", "bs=1M", "iflag=skip_bytes,count_bytes",
                            "conv=sparse", "status=none", f"skip={part['start'] * 512}",
                            f"count={part['size'] * 512}"], check=True)
            assert Path(copy.name).stat().st_size == part["size"] * 512
            with (work / (name + "-fsck.log")).open("xb") as report:
                subprocess.run([*command, copy.name], check=True, stdout=report, stderr=subprocess.STDOUT)
    print("Read-only FAT32 and ext4 consistency checks passed", flush=True)


def check(args, work, scratch, before):
    disk = scratch / "target.img"
    raw = sector(disk, 0)
    if not args.native:
        assert raw[2:10] == b"XJBIOS01"
        block, stage, esp, size = struct.unpack_from("<HQQI", raw, 10)
        assert block == 512 and size == ESP and stage == esp + ESP - 2048
        assert esp == (FIRST if before else GUARD)
        with disk.open("rb") as f:
            f.seek(stage * 512)
            code = f.read(32768)
        with args.iso.open("rb") as f:
            f.seek(struct.unpack_from("<Q", sector(args.iso, 0), 12)[0] * 512)
            assert code == f.read(32768)
        assert sum(struct.unpack("<16384H", code)) & 0xffff == struct.unpack_from("<H", raw, 84)[0]
    else:
        assert not any(raw[:440])
        esp = FIRST if before else GUARD
    scheme = args.scheme if before else ("gpt" if args.firmware == "uefi" else "mbr")
    table = json.loads(subprocess.check_output(["sfdisk", "--json", disk]))["partitiontable"]
    assert table["label"] == ("dos" if scheme == "mbr" else "gpt")
    (work / "table.json").write_text(json.dumps(table, indent=2))
    boot = next(p for p in table["partitions"] if p["start"] == esp)
    root = next(p for p in table["partitions"] if p["start"] == esp + ESP)
    assert boot["size"] == ESP and root["start"] + root["size"] == END
    if scheme == "mbr":
        assert boot["type"] == "ef" and root["type"] == "83" and boot.get("bootable")
    else:
        subprocess.run(["sgdisk", "-v", disk], check=True)
    expected = scratch / "expected"
    subprocess.run(["xorriso", "-osirrox", "on", "-indev", args.iso, "-extract",
                    "/installer/boot-files/EFI/XJ380", expected], stderr=subprocess.PIPE, check=True)
    for name in ("root.bin", "kernel.krl", "BOOTX64.EFI"):
        output = scratch / name
        subprocess.run(["mcopy", "-i", f"{disk}@@{esp * 512}", f"::/EFI/XJ380/{name}", output], check=True)
        if name != "root.bin":
            assert digest(output) == digest(expected / name)
    fallback = scratch / "fallback.efi"
    subprocess.run(["mcopy", "-i", f"{disk}@@{esp * 512}", "::/EFI/BOOT/BOOTX64.EFI", fallback], check=True)
    assert digest(fallback) == digest(expected / "BOOTX64.EFI")
    assert root["node"] == str(disk) + ("3" if before else "1")
    assert boot["node"] == str(disk) + "2"
    binding = (scratch / "root.bin").read_bytes()
    assert len(binding) == 96 and binding[:8] == b"XJROOT01" and binding[8] == (3 if scheme == "mbr" else 1)
    sb = sector(disk, root["start"] + 2)
    assert sb[56:58] == b"\x53\xef" and sb[104:120] == binding[64:80]
    if scheme == "mbr":
        assert binding[16:20] == raw[440:444]
        assert struct.unpack_from("<IIII", binding, 32) == (3 if before else 1, root["start"], root["size"], 0x83)
    if args.fsck:
        check_filesystems(disk, boot, root, work, scratch)
    print("Verified target partition, activation, ext4 UUID and protected ranges", flush=True)


def desktop_shell(guest):
    width, _, _ = guest.frame()
    click(guest, width // 3, 88)  # Dismiss the modal context menu on the desktop.
    time.sleep(1)
    click(guest, width * 3 // 16 + 123, 12)  # Terminal in the desktop top bar.
    yellow = b"\xff\xf2\x00"
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        _, _, pixels = guest.frame()
        if pixels.count(b"\xff\xff\xff") > 200000 and pixels.count(yellow) > 500:
            break
        time.sleep(1)
    else:
        guest.screen("terminal-timeout")
        raise AssertionError("desktop did not launch the terminal")
    # The shell draws a second yellow user prompt only after the command.
    before = pixels.count(yellow)
    for key in ("p", "w", "d", "ret"):
        guest.key(key)
    for attempt in range(20):
        if guest.frame()[2].count(yellow) > before + 500:
            guest.screen("terminal")
            print("Desktop launched the shell and returned to the prompt after pwd", flush=True)
            return
        if attempt == 3:
            # With the default IME the first Enter can commit the Latin
            # letters without submitting the line to the shell.
            guest.key("ret")
        time.sleep(1)
    guest.screen("prompt-timeout")
    raise AssertionError("missing second shell prompt")


def first_desktop(guest):
    # Each firmware has a disposable overlay with no network. Create an
    # account only there, then exercise the real desktop right-click menu.
    password = secrets.token_hex(6)
    time.sleep(1)
    for field in ("guestcheck", password, password):
        for char in field:
            guest.call("human-monitor-command", **{"command-line": "sendkey " + char + " 60"})
            time.sleep(0.35)
        guest.key("tab")
    guest.key("ret")
    time.sleep(5)
    deadline = time.monotonic() + 120
    while time.monotonic() < deadline:
        guest.call("human-monitor-command", **{"command-line": "mouse_button 2"})
        time.sleep(0.25)
        guest.call("human-monitor-command", **{"command-line": "mouse_button 0"})
        time.sleep(1.5)
        _, _, pixels = guest.frame()
        # user/desktop draws a 188 x 90 menu with a blue top rule and
        # two inset separators. A closed login window alone cannot pass.
        if (b"\x0f\x6c\xbf" * 135 in pixels and b"\xd5\xe3\xef" * 145 in pixels and
                pixels.count(b"\xf6\xfb\xff") > 10000):
            guest.screen("desktop-menu")
            print("First account created and desktop responded to mouse input", flush=True)
            return desktop_shell(guest)
        time.sleep(1)
    guest.screen("desktop-timeout")
    raise AssertionError("first account did not reach an interactive desktop")


def boot(args, work, scratch, firmware):
    guest = Guest(args, work / ("boot-" + firmware), scratch, firmware, True)
    try:
        if not args.release:
            log = guest.wait("Creating User Process. Process Name: login", 120)
            assert "Mount bound ext4 root OK" in log
            assert ("BIOS: root binding and kernel verified" if firmware == "bios" else
                    "Bound root descriptor and ESP kernel verified.") in log
        log = guest.wait_ui("login")
        if firmware == "bios":
            assert "BIOS: root binding and kernel verified" in log
        guest.screen("login")
        if firmware == args.firmware == "uefi":
            scheme = "MBR" if args.scheme == "mbr" else "GPT"
            assert re.search(r'BdsDxe: starting Boot[0-9A-Fa-f]+ "XJ380" from HD\(\d+,' + scheme + ",", log), \
                "firmware did not use the registered XJ380 boot entry"
        print(f"{firmware}: installed system launched login without the ISO", flush=True)
        if args.desktop:
            first_desktop(guest)
    finally:
        guest.stop()


def identity_checks(args, work, scratch):
    # Boot the installed disk with a lower-numbered AHCI disk ahead of it.
    # Copying just sector 0 gives the other disk identical slot geometry
    # without a usable root. Neither firmware should boot that device.
    source = sector(scratch / "target.img", 0)
    for duplicate in (False, True):
        name = "duplicate" if duplicate else "unrelated"
        other = scratch / (name + ".img")
        mbr = bytearray(source)
        mbr[:440] = bytes(440)
        if not duplicate:
            mbr[441] ^= 0x55
        with other.open("xb") as f:
            f.truncate(SECTORS * 512)
            f.write(mbr)
        guest = Guest(args, work / name, scratch, "bios", True, other)
        try:
            if duplicate:
                log = guest.wait(r"Bound root refused: -[0-9]+ .no legacy fallback", 90)
                assert "Mount bound ext4 root OK" not in log and "Process Name: login" not in log
            else:
                log = guest.wait("Creating User Process. Process Name: login", 90)
                assert "Mount bound ext4 root OK" in log
            assert log.count("MBR Partition(") >= 4
            guest.screen(name)
            print("Identity check passed", name, flush=True)
        finally:
            guest.stop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--firmware", choices=("bios", "uefi"), default="bios")
    parser.add_argument("--scheme", choices=("blank", "mbr", "gpt"), default="mbr")
    parser.add_argument("--transport", choices=("cd", "usb"), default="cd")
    parser.add_argument("--usb-mib", type=int, help="capacity of a larger raw USB device in MiB")
    parser.add_argument("--bus", choices=("ahci", "nvme", "ide"), default="ahci")
    parser.add_argument("--release", action="store_true", help="verify the UI when kernel UART logging is disabled")
    parser.add_argument("--second-disk", action="store_true", help="select disk 1 and compare the whole first disk")
    parser.add_argument("--desktop", action="store_true", help="test account setup, desktop and shell on overlays")
    parser.add_argument("--fsck", action="store_true", help="verify private FAT/ext4 copies after installation")
    parser.add_argument("--legacy-cpu", action="store_true", help="qemu64 without RDSEED, RDRAND or virtio RNG")
    parser.add_argument("--no-1g", action="store_true", help="disable the 1 GiB CPU page feature")
    parser.add_argument("--check-identity", action="store_true", help="attach a second MBR disk after installation")
    parser.add_argument("--native", action="store_true", help="use existing UEFI/GPT defaults without F4")
    parser.add_argument("--tools", action="store_true", help="exercise MBR format, delete and create instead of install")
    parser.add_argument("--probe-only", action="store_true", help="stop after source and target detection")
    parser.add_argument("--iso", type=Path, default=DUAL / "XJ380-installer-dual.iso")
    args = parser.parse_args()
    assert not (ROOT / ".dontclean").exists()
    assert not (args.fsck or args.desktop) or not (args.probe_only or args.tools)
    assert not args.second_disk or (args.bus == "ahci" and not (args.tools or args.probe_only or args.check_identity))
    assert not args.native or (args.firmware == "uefi" and args.scheme != "mbr")
    assert not args.tools or (args.scheme == "mbr" and not args.probe_only and not args.check_identity)
    assert not args.check_identity or (args.scheme == "mbr" and not args.probe_only and not args.release)
    args.iso = args.iso.resolve(strict=True)
    assert args.iso.is_file()
    assert args.usb_mib is None or (args.transport == "usb" and args.usb_mib * MIB >= args.iso.stat().st_size)
    results = DUAL / "tests"
    results.mkdir(exist_ok=True)
    work = Path(tempfile.mkdtemp(dir=results, prefix=f"{args.firmware}-{args.scheme}-{args.transport}-"))
    print(work, flush=True)
    sha = digest(args.iso)
    print("Installer SHA-256", sha, flush=True)
    with tempfile.TemporaryDirectory(prefix="xj380-guest-") as tmp:
        scratch = Path(tmp)
        print("Disposable disks", scratch, flush=True)
        if args.second_disk:
            spare = scratch / "first.img"
            seed(spare, "blank")
            with spare.open("r+b") as f:
                f.seek(8 * MIB)
                f.write(b"unselected device")
            first_hash = digest(spare)
        before = seed(scratch / "target.img", args.scheme)
        install(args, work, scratch)
        if args.transport == "usb":
            # Compare the writable emulated USB device, not just its immutable
            # backing ISO. Any guest write that alters the medium must fail.
            subprocess.run(["qemu-img", "compare", "-q", "-f", "raw", "-F", "qcow2", args.iso,
                            scratch / "source.qcow2"], check=True)
            print("USB installer contents unchanged", flush=True)
        if before:
            after = protected(scratch / "target.img", args.scheme)
            (work / "protected.json").write_text(json.dumps(dict(before=before, after=after), indent=2))
            assert before == after, "unselected sectors or disk identity changed"
        if args.second_disk:
            assert digest(spare) == first_hash, "first disk changed while installing on the second"
            (work / "first-disk.sha256").write_text(first_hash + "\n")
            print("Unselected first disk unchanged", flush=True)
        if not args.tools and not args.probe_only:
            check(args, work, scratch, before)
            boot(args, work, scratch, args.firmware)
            if not args.native:
                boot(args, work, scratch, "uefi" if args.firmware == "bios" else "bios")
            if args.check_identity:
                identity_checks(args, work, scratch)
    assert digest(args.iso) == sha
    (work / "pass.json").write_text(json.dumps(dict(vars(args), iso=str(args.iso), sha256=sha), indent=2))
    print("PASS", flush=True)


if __name__ == "__main__":
    main()
