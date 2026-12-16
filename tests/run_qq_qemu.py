#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Launch the packaged QQ shortcut in a disposable guest. Never submit a login."""
import argparse
import os
from pathlib import Path
import shutil
import tempfile
import time

from run_busyterm_qemu import seed_existing_image
from run_wine_qemu import ROOT, GuestExt4, boot, build, read_ppm, require_unlocked, seed_desktop
from tools import qq_runtime


def seed_copy(source, work):
    image = work / "desktop.img"
    shutil.copyfile(source, image)
    stage = work / "stage"
    (stage / "system/config").mkdir(parents=True)
    (stage / "apps/glibc-host").mkdir(parents=True)
    # Only position the icon. First login must discover the packaged shortcut.
    seed_desktop(stage, "QQ.jlo")
    seed_existing_image(image, stage, work)
    (work / "seed-root.img").unlink()
    with GuestExt4(image) as disk:
        for source_name, target in qq_runtime.FILES.items():
            if disk.read_file("/" + target) != (qq_runtime.RESOURCES / source_name).read_bytes():
                raise AssertionError("wrong desktop entry in guest: " + target)
    return image


def panel_visible(frame, panel):
    # The pinned client opens a 320x460 Wayland window at (32,32) on a
    # 1280x768 desktop. Check its contents, not just the window creation log.
    width, height, rgb = frame
    if (width, height) != (1280, 768):
        return False

    def pixels(left, top, right, bottom):
        for y in range(top, bottom):
            for x in range(left, right):
                i = (y * width + x) * 3
                yield rgb[i:i + 3]

    if panel == "account":
        # White account and password fields, red scarf and blue login button.
        fields = all(min(p) > 245 for y in (205, 255) for p in pixels(115, y, 135, y + 1))
        scarf = sum(r > 185 and g < 70 and b < 70 for r, g, b in pixels(170, 112, 215, 132))
        blue = sum(b > 225 and b - r > 45 for r, g, b in pixels(85, 345, 155, 365))
        return fields and scarf > 90 and blue > 1200

    logo = sum(b > 230 and b - r > 20 for r, g, b in pixels(165, 79, 220, 107))
    if logo < 100:
        return False
    if panel == "offline":
        silhouette = sum(p == b"\xcc" * 3 for p in pixels(154, 156, 232, 246))
        text = sum(max(p) < 150 for p in pixels(130, 270, 255, 310))
        return silhouette > 3000 and text > 300
    # Three dark finder patterns and a populated matrix distinguish a real
    # scan prompt from the loading animation. Do not decode the login code.
    for x, y in ((102, 187), (248, 187), (102, 334)):
        if sum(max(p) < 110 for p in pixels(x, y, x + 34, y + 34)) < 270:
            return False
    return sum(max(p) < 110 for p in pixels(139, 186, 245, 250)) > 900


def exercise(vm, disk, online, timeout):
    deadline = time.monotonic() + timeout
    panel = "scan" if online else "offline"
    while time.monotonic() < deadline:
        serial = vm.healthy()
        if "Cannot map ELF /opt/QQ/qq" in serial or "WSOD HALTED" in serial:
            raise AssertionError("guest could not run QQ")
        if "execve process name :qq " not in serial:
            vm.approve_permission()
        elif "WAYLAND_NATIVE_WINDOW" in serial and "size=320x460 " in serial:
            # Keep intermediate frames in the temporary VM directory only.
            raw = vm.runtime / "panel.tmp"
            vm.monitor("screendump " + str(raw))
            if panel_visible(read_ppm(raw), panel):
                if panel == "scan":
                    vm.click(150, 455)
                    panel = "account"
                else:
                    time.sleep(2)
                    if panel_visible(read_ppm(vm.screenshot("qq-" + panel)), panel):
                        return
        time.sleep(1)
    raise AssertionError("timeout waiting for QQ " + panel + " panel")


def main():
    require_unlocked(ROOT)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, default=ROOT / os.environ.get("QQ_IMAGE", "out/qq/XJ380-qq.img"))
    parser.add_argument("--output", type=Path, required=True, help="new directory for screenshots and logs")
    parser.add_argument("--online", action="store_true", help="load the scan prompt, then switch to account login")
    parser.add_argument("--timeout", type=int, default=240)
    args = parser.parse_args()
    os.environ["QQ_NETWORK"] = "user" if args.online else "none"
    output = args.output.resolve()
    output.mkdir(parents=True)
    with tempfile.TemporaryDirectory(prefix="xj380-qq-test-") as temporary:
        disk = seed_copy(args.image, Path(temporary))
        boot(disk, output, args.online, 4, args.timeout, desktop_test=exercise,
             command_factory=build.qq_qemu_command, icon_point=(1175, 305))
    print("PASS: QQ desktop launch and " + ("scan-to-account switch" if args.online else "offline panel"))


if __name__ == "__main__":
    main()
