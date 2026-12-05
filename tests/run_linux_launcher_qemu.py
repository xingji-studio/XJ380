#!/usr/bin/env python3
"""Install test desktop entries in a private root and drive the production launcher with QEMU input."""
import argparse
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import time

from run_busyterm_qemu import ROOT, TerminalVM, build, partition, read_ppm, read_result, require_unlocked, run
from run_browser_qemu import ppm_to_png


USER = "runtimeprobe"


def stage(root, work, mode):
    build.stage_full_system(root, include_linux_compat=False)
    home = root / "users" / USER
    home.mkdir(parents=True)
    (home / "desktop").mkdir()

    def account(name, kind, password):
        return struct.pack("<64si7?5xQQi64s4x", name.encode(), kind, *([True] * 7), 0, 0, 0, password.encode())

    (root / "system/config/usereg.dat").write_bytes(
        struct.pack("<i4x", 2) + account("Root", 0, "") + account(USER, 2, "shell123") + bytes(168 * 126))
    (home / "settings.json").write_text('{"language":0,"input_method":{"mode":"en"}}\n')
    settings = root / "settings.json"
    config = json.loads(settings.read_text()) if settings.exists() else {"input_method": {}}
    config.setdefault("input_method", {})["mode"] = "en"
    settings.write_text(json.dumps(config))
    apps = root / "usr/share/applications"
    personal = home / ".local/share/applications"
    apps.mkdir(parents=True, exist_ok=True)
    personal.mkdir(parents=True)
    icon = root / "usr/share/icons/hicolor/16x16/apps/compat-proof.png"
    icon.parent.mkdir(parents=True)
    ppm = work / "test-icon.ppm"
    ppm.write_bytes(b"P6\n16 16\n255\n" + bytes((230, 24, 144)) * 256)
    ppm_to_png(ppm, icon)
    script = root / "usr/bin/launcher-pty-check"
    script.write_text('printf "cwd=%s home=%s\\n" "$PWD" "$HOME"\n'
                      'for fd in 0 1 2; do if test -t "$fd"; then echo "fd $fd: tty"; '
                      'else echo "fd $fd: not a tty"; fi; done\n'
                      'test -t 0 && test -t 1 && test -t 2 && test "$PWD" = /users/runtimeprobe '
                      '&& echo launcher-pty-ok > launcher-proof.txt\n')
    common = ('[Desktop Entry]\nType=Application\nExec=/usr/bin/bash /usr/bin/launcher-pty-check\n'
              'Terminal=true\nTryExec=/usr/bin/bash\nIcon=compat-proof\n')
    target = common
    if mode == "wayland":
        program = root / "usr/bin/wayland-launcher-probe"
        run("cc", "-O2", "-Wall", "-Wextra", "-Werror", ROOT / "tests/linux_launcher_wayland_probe.c", "-o", program)
        target = ("[Desktop Entry]\nType=Application\nExec=/usr/bin/wayland-launcher-probe\n"
                  "TryExec=/usr/bin/wayland-launcher-probe\nIcon=compat-proof\n")
    (apps / "compat-proof.desktop").write_text(target + "Name=Compat Probe\nName[zh_CN]=兼容性测试\nKeywords=quartzproof;\n")
    (apps / "personal.desktop").write_text(common + "Name=System Copy\n")
    (personal / "personal.desktop").write_text(common + "Name=User Override\n")
    (apps / "hidden-proof.desktop").write_text(common + "Name=Hidden Probe\n")
    (personal / "hidden-proof.desktop").write_text("[Desktop Entry]\nHidden=true\n")


def boot(image, work, accel, mode):
    vm = TerminalVM(work)
    with tempfile.TemporaryDirectory(prefix="xj380-launcher-") as temporary, (work / "qemu.log").open("wb") as log:
        monitor = Path(temporary) / "hmp.sock"
        (work / "hmp.sock").symlink_to(monitor)
        command = ["qemu-system-x86_64", "-machine", "q35", "-accel", accel,
                   "-cpu", "host" if accel == "kvm" else "max", "-m", "2048", "-smp", "4", "-bios", str(ROOT / "OVMF.fd"),
                   "-object", "rng-builtin,id=rng0", "-device", "virtio-rng-pci,rng=rng0",
                   "-display", "none", "-monitor", f"unix:{monitor},server=on,wait=off", "-no-reboot",
                   "-serial", "file:" + str(work / "serial.log"), "-nic", "none", "-drive",
                   f"if=none,id=system,format=raw,file={image},cache=writeback", "-device", "ahci,id=ahci",
                   "-device", "ide-hd,bus=ahci.0,drive=system,bootindex=0"]
        vm.process = subprocess.Popen(command, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        try:
            vm.wait(lambda: "XJ380 Boot Manager" in vm.serial(), 60, "boot-menu")
            if "Root Dir Open Success." not in vm.serial():
                vm.key("ret")
            vm.wait(lambda: "Process Name: login" in vm.serial(), 120, "login")
            next_check = 0.0

            def login_visible():
                nonlocal next_check
                if time.monotonic() < next_check:
                    return False
                next_check = time.monotonic() + 3
                width, height, pixels = read_ppm(vm.screenshot("login-ready"))
                return (width, height) == (1280, 768) and all(
                    min(pixels[(182 * width + x) * 3:(182 * width + x) * 3 + 3]) > 220 for x in (155, 380))

            vm.wait(login_visible, 120, "login-form")
            vm.screenshot("login")
            vm.click(210, 180)
            vm.text("shell123")
            vm.key("ret")
            vm.wait(lambda: "graphics: desktop launch pid=" in vm.serial() and
                    "graphics: dock launch attempt=" in vm.serial(), 120, "desktop")
            time.sleep(4)
            vm.key("meta_l-spc")
            vm.wait(lambda: "Process Name: launcher" in vm.serial(), 30, "launcher")
            time.sleep(3)
            vm.screenshot("all-results")
            vm.click(470, 243)
            next_check = 0.0
            expected_icon = bytes((230, 24, 144))

            def catalog_visible():
                nonlocal next_check
                if time.monotonic() < next_check:
                    return False
                next_check = time.monotonic() + 2
                return read_ppm(vm.screenshot("linux-apps"))[2].count(expected_icon) >= 400

            vm.wait(catalog_visible, 25, "linux-catalog")
            vm.text("quartzproof")
            next_check = 0.0

            def search_visible():
                nonlocal next_check
                if time.monotonic() < next_check:
                    return False
                next_check = time.monotonic() + 2
                return 200 <= read_ppm(vm.screenshot("linux-search"))[2].count(expected_icon) < 400

            vm.wait(search_visible, 30, "linux-keyword-search")
            vm.key("ret")
            marker = "busyterm: shell exited" if mode == "terminal" else "Process wayland-launcher-probe exit with code 0"
            vm.wait_shell(marker, 1, False)
            assert ("WAYLAND_NATIVE_READY" in vm.serial()) == (mode == "wayland")
            vm.screenshot("after-launch")
            time.sleep(3)
            vm.healthy()
        except Exception:
            if vm.process.poll() is None:
                vm.screenshot("failure")
            raise
        finally:
            if vm.process.poll() is None:
                try:
                    vm.monitor("quit")
                    vm.process.wait(timeout=10)
                finally:
                    if vm.process.poll() is None:
                        vm.process.kill()
                        vm.process.wait(timeout=5)
        assert vm.process.returncode == 0


def main():
    require_unlocked(ROOT)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--mode", choices=("terminal", "wayland"), default="terminal")
    parser.add_argument("--accel", choices=("kvm", "tcg"), default="kvm" if os.access("/dev/kvm", os.R_OK | os.W_OK) else "tcg")
    args = parser.parse_args()
    work = args.work.resolve()
    work.mkdir(parents=True)
    root, image = work / "root", work / "launcher.img"
    stage(root, work, args.mode)
    run("python3", ROOT / "OpenXJ380/tools/make_disk_image.py", "--root", root, "--image", image, "--fs", "ext4")
    shutil.rmtree(root)
    boot(image, work, args.accel, args.mode)
    extracted = work / "root.img"
    partition(image, extracted)
    file, expected = ("launcher-proof.txt", "launcher-pty-ok") if args.mode == "terminal" else (
        "wayland-proof.txt", "launcher-wayland-roundtrip-ok")
    assert read_result(extracted, file) == expected
    (work / "result.json").write_text(json.dumps({"result": "PASS", "production_launcher": True,
        "linux_keyword_search": True, "png_icon": True, "guest_file_readback": True, "mode": args.mode,
        "guest_shutdown": False}) + "\n")


if __name__ == "__main__":
    main()
