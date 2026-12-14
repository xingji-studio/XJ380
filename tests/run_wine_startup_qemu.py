#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Time Notepad on an empty prefix and again after a clean wineserver exit."""
import argparse
import json
from pathlib import Path
import re
import tempfile
import time

from run_wine_qemu import HOME, ROOT, boot, build, require_unlocked, seed_desktop
from tools import wine_runtime as wine

FRAME = r"WAYLAND_FRAME surface=(\d+) size=721x512 [^\n]*presented=1"
PREFIX = HOME + "/wine-data/prefix/"


def measure(vm, disk, token, timeout):
    deadline = time.monotonic() + timeout

    def wait_for(pattern, offset, permissions=False):
        next_check = time.monotonic() + 1.5
        while time.monotonic() < deadline:
            serial = vm.healthy()
            if "WSOD HALTED" in serial:
                raise AssertionError("kernel WSOD")
            match = re.search(pattern, serial[offset:])
            if match:
                return time.monotonic(), match, offset + match.end()
            if permissions and time.monotonic() >= next_check:
                vm.approve_permission()
                next_check = time.monotonic() + 2
            time.sleep(.05)
        raise AssertionError("timeout waiting for " + pattern)

    exec_counts = {}

    def launch(offset, name):
        # Include prestarting the server in the first-run cost. Reopens and
        # older launchers may execute the loader before the server.
        start, _, first = wait_for(r"execve process name :wine(?:server)?64 ", offset, permissions=True)
        end, frame, after = wait_for(FRAME, first)
        log = vm.serial()[offset:after]
        counts = {exe: log.count("execve process name :" + exe + " ") for exe in ("wine64", "wineserver64")}
        if not all(counts.values()):
            raise AssertionError(f"missing Wine loader or new server during {name}: {counts}")
        exec_counts[name] = counts
        elapsed = round(end - start, 3)
        print(name, elapsed, "seconds", flush=True)
        time.sleep(1.7)
        vm.screenshot(name)
        return elapsed, frame[1], after

    fresh, surface, after = launch(0, "fresh-prefix")
    vm.key("alt-f4")
    # Ignore earlier exits of the daemon's parent and helper processes.
    _, _, closed = wait_for("WAYLAND_WINDOW_FRAMES surface=" + surface + " ", after)
    _, status, _ = wait_for(r"task: Process wineserver64 exit with code (-?\d+)\.", closed)
    if status[1] != "0":
        raise AssertionError("wineserver exit code " + status[1])
    sizes = {}
    for name in ("system.reg", "user.reg", ".update-timestamp", "drive_c/windows/system32/kernel32.dll"):
        data = disk.read_file(PREFIX + name, 32 << 20)
        if not data or (name.endswith(".reg") and not data.startswith(b"WINE REGISTRY Version 2")):
            raise AssertionError("invalid prefix file " + name)
        sizes[name] = len(data)

    time.sleep(1)
    offset = len(vm.serial())
    vm.click(1175, 287, double=True)
    existing, _, _ = launch(offset, "existing-prefix")
    return {"fresh_prefix_seconds": fresh, "existing_prefix_seconds": existing, "prefix_bytes": sizes,
            "exec_counts": exec_counts}


def main():
    require_unlocked(ROOT)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--disk-dir", type=Path, help="temporary image directory, e.g. /dev/shm")
    parser.add_argument("--cpus", type=int, choices=(1, 4), default=1)
    parser.add_argument("--timeout", type=int, default=900, help="seconds for both launches after desktop login")
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True)
    result = {"status": "FAIL", "cpus": args.cpus, "image_mib": 3650}
    try:
        with tempfile.TemporaryDirectory(prefix="wine-startup-", dir=args.disk_dir or output) as tmp:
            image = Path(tmp).resolve() / "desktop.img"
            with tempfile.TemporaryDirectory(prefix="wine-stage-") as work:
                root = Path(work) / "root"
                build.stage_full_system(root, include_linux_compat=True, filesystem="ext4")
                result["inputs"] = wine.stage_desktop(root)
                result["kernel_sha256"] = wine.terminal.digest(root / "system/kernel.krl")
                home = seed_desktop(root, "Notepad.jlo")
                (home / "desktop/Notepad.jlo").write_text(json.dumps({
                    "Path": "/apps/Windows/Notepad.exe", "Icon": "/system/resources/icon/terminal.png"}))
                wine.build_disk(root, image, size_mib=result["image_mib"])
            result.update(boot(image, output, "", args.cpus, args.timeout, desktop_test=measure))
        result["status"] = "PASS"
    except Exception as exc:
        result["error"] = str(exc)
        raise
    finally:
        (output / "result.json").write_text(json.dumps(result, indent=2) + "\n")


if __name__ == "__main__":
    main()
