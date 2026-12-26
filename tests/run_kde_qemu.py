# SPDX-License-Identifier: Apache-2.0
"""Try the installed Plasma desktop after a real login on an owned ext4 image.

This records startup evidence and logs. A package install or an exec marker is
not treated as proof of a usable Plasma desktop. Requires ninja all/prepare.
"""
import argparse
import hashlib
import importlib.util
import json
import os
import re
import shutil
from pathlib import Path
import struct
import subprocess
import sys
import time

from run_busyterm_qemu import TerminalVM, partition

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools import ninja_build as build
from tools.build_guard import require_unlocked
from tools.elf_runtime import Elf, validate_closure


def validate_graphics_module_abi(kernel_path, graphics_path, gpu_path):
    """Check required graphics imports against the real loader's symbol providers."""
    def symbols(path, *flags):
        result = subprocess.run(["nm", "-P", *flags, str(path)],
                                capture_output=True, text=True, check=True)
        return [line.split() for line in result.stdout.splitlines()]

    kernel = Elf.read(kernel_path)
    bounds = {name: int(value[0], 16) for name, _, *value in symbols(kernel_path)
              if name in ("__ksymtab_start", "__ksymtab_end")}
    start, end = bounds["__ksymtab_start"], bounds["__ksymtab_end"]
    entry = struct.Struct("<QQ")  # dlfunc_t: name pointer, address
    exports = {kernel.string(kernel.address(name)) for name, address in
               entry.iter_unpack(kernel.slice(kernel.address(start), end - start)) if address}
    gpu_exports = {name for name, *_ in symbols(gpu_path, "-D", "--defined-only", "-g")}

    def kernel_name(symbol):
        # The loader also accepts simple Itanium C++ names by their base name.
        match = re.match(r"^_Z([0-9]+)([A-Za-z_].*)", symbol)
        return match[2][:int(match[1])] if match else symbol

    missing = sorted(name for name, kind, *_ in symbols(graphics_path, "-D", "--undefined-only")
                     if kind == "U" and name not in gpu_exports and name not in exports
                     and kernel_name(name) not in exports | gpu_exports)
    if missing:
        raise ValueError("graphics.sys has unresolved imports: " + ", ".join(missing))


def stage_qt_diagnostics(stage, binary, signal_probe=None):
    """Install opt-in probes in this runner's private root only."""
    destination = stage / "usr/libexec/xj380"
    destination.mkdir(parents=True, exist_ok=True)
    probe = destination / "linux-qt-probe"
    shutil.copy2(binary, probe)
    probe.chmod(0o755)
    programs = ["/usr/libexec/xj380/linux-qt-probe", "/usr/bin/timeout", "/usr/bin/env",
                "/usr/lib/qt6/plugins/platforms/libqwayland.so",
                "/usr/lib/qt6/plugins/platforms/libqoffscreen.so",
                "/usr/lib/qt6/plugins/platformthemes/KDEPlasmaPlatformTheme6.so"]
    if signal_probe:
        target = destination / "linux-signal-wait-probe"
        shutil.copy2(signal_probe, target)
        target.chmod(0o755)
        programs.append("/usr/libexec/xj380/linux-signal-wait-probe")
    closure = validate_closure(stage, programs, ("/usr/lib", "/lib", "/lib64"))
    session = stage / "usr/bin/xj380-plasma-session"
    # Resume staging reinstalls the production launcher before this function.
    shutil.copy2(session, destination / "plasma-session")
    shutil.copy2(ROOT / "tests/fixtures/kde-qt-diagnostic-session.sh", session)
    session.chmod(0o755)
    return {"probe_sha256": hashlib.sha256(probe.read_bytes()).hexdigest(),
            "dependencies": closure, "logs": "/users/kdeprobe/.xj380-linux-gui/application-*.log"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifact-dir", type=Path, required=True)
    parser.add_argument("--desktop", choices=("kde", "native", "kms-test", "kde-drm-test"), default="kde")
    parser.add_argument("--timeout", type=int, default=180, help="observe this many seconds after login")
    parser.add_argument("--resume-stage", action="store_true", help="reuse this runner's interrupted private staging tree")
    parser.add_argument("--resume-image", action="store_true", help="boot this runner's existing private image")
    parser.add_argument("--image-only", action="store_true", help="prepare the private image without launching QEMU")
    parser.add_argument("--qt-probe", type=Path, help="install a compiled linux_qt_probe.cpp and diagnostic session")
    parser.add_argument("--signal-probe", type=Path, help="run linux_signal_wait_probe.c before the Qt diagnostics")
    options = parser.parse_args()
    kms_test = options.desktop == "kms-test"
    kwin_drm_test = options.desktop == "kde-drm-test"
    if (kms_test or kwin_drm_test) and (not options.image_only or options.resume_image or options.resume_stage):
        parser.error("DRM diagnostics require a new --image-only staging directory")
    if options.qt_probe and (options.desktop != "kde" or options.resume_image):
        parser.error("--qt-probe requires a newly staged KDE image")
    if options.qt_probe and not options.qt_probe.is_file():
        parser.error("--qt-probe must name an existing Linux x86_64 ELF")
    if options.signal_probe and (not options.qt_probe or not options.signal_probe.is_file()):
        parser.error("--signal-probe requires --qt-probe and an existing Linux x86_64 ELF")
    require_unlocked(ROOT)
    work = options.artifact_dir.resolve()
    work.mkdir(parents=True, exist_ok=options.resume_stage or options.resume_image)
    image = work / "system.img"
    if options.resume_image and not image.is_file():
        raise ValueError("no private image to resume")
    if not options.resume_image:
        stage = work / "stage"
        os.environ["IMAGE_DESKTOP"] = "native" if kms_test else "kde" if kwin_drm_test else options.desktop
        os.environ.setdefault("IMAGE_TOOLCHAIN", "none")
        print("Staging prepared root and production desktop into", work, flush=True)
        if options.resume_stage:
            if not (stage / "apps/system/login/login.elf").is_file() or (work / "system.img").exists():
                raise ValueError("resume requires an interrupted staging tree without an image")
            shutil.copy2(ROOT / "out/kernel.krl", stage / "system/kernel.krl")
            build.copy_modules(stage)
            build.run(["sh", "tools/stage_desktop_session.sh", str(stage)])
            build.stage_terminal_runtime(stage)
            build.stage_native_environment(stage)
        else:
            build.stage_full_system(stage, include_linux_compat=not kms_test)
        validate_graphics_module_abi(stage / "system/kernel.krl", stage / "system/mod/graphics.sys",
                                     stage / "system/mod/gpu.sys")
        if kms_test:
            target = stage / "usr/libexec/xj380/kms-probe.elf"
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / "out/kms-probe.elf", target)
            target.chmod(0o755)
        if kwin_drm_test:
            target = stage / "usr/libexec/xj380/kwin-drm-test"
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / "tests/fixtures/kwin-drm-test.sh", target)
            target.chmod(0o755)
            shutil.copy2(ROOT / "out/drm-identity-probe", target.with_name("drm-identity-probe"))
            shutil.copy2(ROOT / "out/wayland-frame-probe", target.with_name("wayland-frame-probe"))
            validate_closure(stage, ["/usr/bin/kwin_wayland", "/usr/bin/dbus-run-session", "/usr/bin/timeout",
                                     "/usr/bin/mktemp", "/usr/bin/tail", "/usr/bin/sleep",
                                     "/usr/libexec/xj380/drm-identity-probe",
                                     "/usr/libexec/xj380/wayland-frame-probe",
                                     "/usr/lib/gbm/dri_gbm.so", "/usr/lib/dri/kms_swrast_dri.so"],
                             ("/usr/lib", "/lib", "/lib64"))
        # All account changes belong to this private fixture.
        def account(name, kind, password):
            return struct.pack("<64si7?5xQQi64s4x", name.encode(), kind, *([True] * 7), 0, 0, 0, password.encode())
        (stage / "system/config/usereg.dat").write_bytes(
            struct.pack("<i4x", 2) + account("Root", 0, "") + account("kdeprobe", 2, "kde123") + bytes(168 * 126))
        (stage / "users/kdeprobe/desktop").mkdir(parents=True, exist_ok=True)
        (stage / "config/desktop/session").write_text(options.desktop + "\n")
        (stage / "settings.json").write_text(json.dumps({"input_method": {"mode": "en"}}))
        if options.qt_probe:
            diagnostic = stage_qt_diagnostics(stage, options.qt_probe, options.signal_probe)
            (work / "qt-diagnostic.json").write_text(json.dumps(diagnostic, indent=2) + "\n")
        spec = importlib.util.spec_from_file_location("kde_disk", ROOT / "OpenXJ380/tools/make_disk_image.py")
        disk_tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(disk_tool)
        image = work / "system.img"
        disk_tool.build_image(stage, image, filesystem="ext4", esp_mib=64, sudo="")
        if kms_test or kwin_drm_test:
            shutil.rmtree(stage)
    if options.image_only:
        print(json.dumps({"image": str(image), "desktop": options.desktop,
                          "account": "kdeprobe", "qemu_started": False}, indent=2), flush=True)
        return
    # Short socket paths also work when the repository has a long mount path.
    import tempfile
    with tempfile.TemporaryDirectory(prefix="xj380-kde-vm-") as runtime:
        runtime = Path(runtime)
        vm = TerminalVM(work, runtime_dir=runtime)
        command = ["qemu-system-x86_64", "-machine", "q35", "-cpu", "max", "-m", "4096", "-smp", "4",
                   "-bios", str(ROOT / "OVMF.fd"), "-display", "none", "-monitor",
                   f"unix:{runtime}/hmp.sock,server=on,wait=off", "-no-reboot", "-serial",
                   "file:" + str(runtime / "serial.log"), "-nic", "user,model=virtio-net-pci",
                   "-drive", f"if=none,id=system,format=raw,file={image},cache=writeback",
                   "-device", "ahci,id=ahci", "-device", "ide-hd,bus=ahci.0,drive=system,bootindex=0"]
        (work / "command.json").write_text(json.dumps(command, indent=2) + "\n")
        result = {"desktop": options.desktop, "usable_desktop_verified": False}
        with (work / "qemu.log").open("wb") as log:
            vm.process = subprocess.Popen(command, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT)
            try:
                vm.wait(lambda: "XJ380 Boot Manager" in vm.serial(), 60, "boot-menu")
                vm.key("ret")
                vm.wait(lambda: "Process Name: login" in vm.serial(), 120, "login")
                time.sleep(3)
                vm.screenshot("login")
                vm.text("kde123")
                vm.key("ret")
                vm.wait(lambda: "Process login exit" in vm.serial(), 90, "authenticated-login")
                deadline = time.monotonic() + options.timeout
                while time.monotonic() < deadline:
                    vm.healthy()
                    vm.approve_permission()
                    time.sleep(2)
                vm.screenshot("desktop-attempt")
                content = vm.serial()
                result.update({"status": "ATTEMPTED", "authenticated_login": True,
                               "session_launcher": "graphics: KDE session launch pid=" in content,
                               "plasma_exec": "execve process name :startplasma-wayland " in content,
                               "kwin_exec": "execve process name :kwin_wayland " in content,
                               "plasmashell_exec": "execve process name :plasmashell " in content,
                               "native_desktop": "graphics: desktop launch pid=" in content})
            except Exception as error:
                result.update({"status": "ERROR", "error": str(error)})
                if vm.process.poll() is None:
                    vm.screenshot("startup-error")
            finally:
                if vm.process.poll() is None:
                    vm.monitor("quit")
                    vm.process.wait(timeout=15)
                (work / "serial.log").write_text(vm.serial())
                (work / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    root = work / "root-after.img"
    partition(image, root)
    logs = subprocess.run(["debugfs", "-R", "ls -p /users/kdeprobe/.xj380-linux-gui", str(root)],
                          capture_output=True, text=True, check=True).stdout
    (work / "linux-gui-directory.txt").write_text(logs)
    for line in logs.splitlines():
        fields = line.split("/")
        if len(fields) > 5 and fields[5].startswith("application-") and fields[5].endswith(".log"):
            name = fields[5]
            output = subprocess.run(["debugfs", "-R", "cat /users/kdeprobe/.xj380-linux-gui/" + name, str(root)],
                                    capture_output=True, check=True).stdout
            (work / name).write_bytes(output)
    print(json.dumps(result, indent=2), flush=True)
    if result["status"] == "ERROR":
        raise SystemExit(1)


if __name__ == "__main__":
    main()
