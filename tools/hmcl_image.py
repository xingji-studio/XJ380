#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build an opt-in, local-only XJ380 image with HMCL and the packaged Minecraft client."""
from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import sys
import tempfile
import zipfile

if __package__:
    from . import jdk_runtime, minecraft_client_profile, ninja_build, terminal_runtime
    from . import vscode_graphics_runtime as graphics
    from .elf_runtime import Elf, validate_closure
else:
    import jdk_runtime
    import minecraft_client_profile
    import ninja_build
    import terminal_runtime
    import vscode_graphics_runtime as graphics
    from elf_runtime import Elf, validate_closure

ROOT = ninja_build.ROOT
PROFILE = ROOT / "integration/hmcl"
CACHE = Path(os.environ.get("BF_DIR", ROOT / "Bf")) / "hmcl-cache"
GRAPHICS = ROOT / "out/vscode/cache"
LEGAL = "system/licenses/hmcl"
HMCL = "HMCL-3.17.3"
JFX = "21.0.8"
MODULES = ("base", "graphics", "controls")


def load_lock(path: Path = PROFILE / "runtime.lock.json") -> dict:
    lock = terminal_runtime.load_lock(path)
    expected = {
        HMCL + ".jar", HMCL + ".tar.gz", f"openjfx-{JFX}_linux-x64_bin-sdk.zip",
        "libXtst-1.2.6.tar.xz", "libXtst-1.2.6_1.x86_64.xbps",
        *(f"javafx-{module}-{JFX}-linux.jar" for module in MODULES),
    }
    archives = [p["archive"] for p in lock["packages"]]
    if (lock.get("usage") != "local-compatibility-acceptance" or lock.get("release_image_inclusion") is not False
            or len(archives) != len(expected) or set(archives) != expected
            or set(lock["libraries"]) != {"libXtst.so.6", "libgthread-2.0.so.0"}):
        raise ValueError("unexpected HMCL runtime lock")
    return lock


def copy_inputs(lock: dict, inputs: Path) -> None:
    # Staging can take several minutes. Verify and use the same private snapshot throughout.
    inputs.mkdir()
    for package in lock["packages"]:
        path = CACHE / package["archive"]
        target = inputs / package["archive"]
        if not path.is_file():
            raise FileNotFoundError(f"missing {path}, run the fetch command")
        shutil.copyfile(path, target)
        if terminal_runtime.digest(target) != package["sha256"]:
            raise ValueError(f"damaged {path}, run the fetch command")


def gtk_lock() -> dict:
    """Select only GTK's dependency tree. The base client already supplies glibc, Xkb and udev."""
    lock = graphics.load_lock()
    selected = {}
    pending = ["libgtk-3.so.0"]
    while pending:
        name = pending.pop()
        spec = lock["libraries"].get(name)
        if name in selected or not spec or spec["package"] == "glibc":
            continue
        selected[name] = spec
        pending.extend(spec["needed"])
    packages = {item["package"] for item in selected.values()}
    lock["libraries"] = selected
    lock["packages"] = [item for item in lock["packages"] if item["name"] in packages]
    lock["package_notices"] = {k: v for k, v in lock["package_notices"].items() if v["package"] in packages}
    lock["data_files"] = {}
    return lock


def fetch(lock: dict, gtk: dict) -> None:
    terminal_runtime.fetch(terminal_runtime.cache_path(), terminal_runtime.load_lock())
    jdk_runtime.fetch(jdk_runtime.cache_path(), jdk_runtime.load_lock())
    minecraft_client_profile.fetch()
    graphics.fetch_inputs(GRAPHICS / "runtime", GRAPHICS / "review", gtk)
    terminal_runtime.fetch(CACHE, lock)


def install_library(root: Path, soname: str, data: bytes) -> None:
    path = "usr/lib/" + soname
    existing = root / path
    if existing.is_symlink() or (existing.exists() and existing.read_bytes() != data):
        raise ValueError("conflicting GTK library: " + soname)
    if not existing.exists():
        jdk_runtime.replace_file(root, path, data, 0o755)


def stage_gtk(root: Path, gtk: dict, lock: dict, inputs: Path) -> None:
    # The graphics fixture has its own libudev. Never install it over Minecraft's Mesa runtime.
    with tempfile.TemporaryDirectory(dir=root.parent) as tmp:
        overlay = Path(tmp)
        graphics.stage(overlay, GRAPHICS / "runtime", GRAPHICS / "review", gtk)
        for soname in gtk["libraries"]:
            install_library(root, soname, (overlay / "usr/lib" / soname).read_bytes())
        for path in graphics.CONFIGURATIONS:
            jdk_runtime.replace_file(root, path, (overlay / path).read_bytes(), 0o644)
        (root / LEGAL).mkdir(parents=True, exist_ok=True)
        (overlay / graphics.LEGAL).rename(root / LEGAL / "gtk")

    # Only these two additional SONAMEs are needed by Glass and AWT.
    archives = {p["archive"]: inputs / p["archive"] for p in lock["packages"]}
    archives.update({p["archive"]: GRAPHICS / "runtime" / p["archive"] for p in gtk["packages"]})
    for soname, spec in lock["libraries"].items():
        data = subprocess.check_output(["tar", "-xOf", archives[spec["archive"]], spec["member"]])
        if hashlib.sha256(data).hexdigest() != spec["sha256"] or Elf(data).soname != soname:
            raise ValueError("unexpected HMCL library: " + soname)
        install_library(root, soname, data)


def stage_notices(root: Path, inputs: Path) -> None:
    for archive, member, target in (
        (HMCL + ".tar.gz", HMCL + "/LICENSE", "HMCL/LICENSE"),
        (HMCL + ".tar.gz", HMCL + "/docs/README_zh_Hans.md", "HMCL/README_zh_Hans.md"),
        ("libXtst-1.2.6.tar.xz", "libXtst-1.2.6/COPYING", "libXtst/COPYING"),
    ):
        data = subprocess.check_output(["tar", "-xOf", inputs / archive, member])
        jdk_runtime.replace_file(root, f"{LEGAL}/{target}", data, 0o644)

    with zipfile.ZipFile(inputs / f"openjfx-{JFX}_linux-x64_bin-sdk.zip") as sdk:
        for module in MODULES:
            prefix = f"javafx-sdk-{JFX}/legal/javafx.{module}/"
            for entry in sdk.namelist():
                if entry.startswith(prefix) and not entry.endswith("/"):
                    path = graphics.member_name(entry.removeprefix(prefix))
                    jdk_runtime.replace_file(root, f"{LEGAL}/javafx.{module}/{path}", sdk.read(entry), 0o644)
            if not (root / LEGAL / f"javafx.{module}/LICENSE").is_file():
                raise ValueError("missing JavaFX license: " + module)
    jdk_runtime.replace_file(root, LEGAL + "/runtime.lock.json", (PROFILE / "runtime.lock.json").read_bytes(), 0o644)


def stage_launcher(root: Path, inputs: Path) -> None:
    home = "usr/share/hmcl"
    jdk_runtime.replace_file(root, home + "/HMCL.jar", (inputs / (HMCL + ".jar")).read_bytes(), 0o644)
    for module in MODULES:
        name = f"javafx-{module}-{JFX}-linux.jar"
        jdk_runtime.replace_file(root, home + "/modules/" + name, (inputs / name).read_bytes(), 0o644)
    checks = ["/usr/lib/jvm/jdk-17/lib/libawt_xawt.so", "/usr/lib/libgtk-3.so.0", "/usr/bin/Xwayland"]
    with zipfile.ZipFile(inputs / f"javafx-graphics-{JFX}-linux.jar") as jar:
        for name in jar.namelist():
            if PurePosixPath(name).name == name and name.startswith("lib") and name.endswith(".so"):
                path = home + "/lib/" + name
                jdk_runtime.replace_file(root, path, jar.read(name), 0o755)
                checks.append("/" + path)
    for name, destination, mode in (
        ("hmcl", "usr/bin", 0o755),
        ("hmcl-minecraft", "usr/bin", 0o755),
        ("hmcl.desktop", "apps", 0o644),
        ("instance-game-settings.json", home, 0o644),
        ("options.txt", home, 0o644),
    ):
        jdk_runtime.replace_file(root, destination + "/" + name, (PROFILE / name).read_bytes(), mode)
    closure = validate_closure(root, checks, ("/usr/lib", "/usr/lib/jvm/jdk-17/lib", "/usr/lib/jvm/jdk-17/lib/server"))
    print(f"Verified HMCL graphics and JVM dependencies ({len(closure)} ELF files)", flush=True)


def build(image: Path, lock: dict, gtk: dict) -> None:
    if image.is_symlink() or image.exists():
        raise FileExistsError(f"choose a new path to preserve the existing disk: {image}")
    image.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=image.parent, prefix="hmcl-") as tmp:
        root = Path(tmp) / "root"
        disk = Path(tmp) / "disk.img"
        inputs = Path(tmp) / "inputs"
        copy_inputs(lock, inputs)
        os.environ.update(IMAGE_MINECRAFT_CLIENT17="1", IMAGE_BUSYBOX="1")
        ninja_build.stage_full_system(root, include_linux_compat=False, filesystem="ext4")
        stage_gtk(root, gtk, lock, inputs)
        stage_notices(root, inputs)
        stage_launcher(root, inputs)
        ninja_build.verify_terminal_runtime(root)
        subprocess.run([
            sys.executable, str(ninja_build.provider_path("tools/make_disk_image.py")),
            "--root", str(root), "--image", str(disk), "--fs", "ext4", "--size-mib", "3400", "--esp-mib", "64",
        ], check=True)
        # Publish only a complete disk, and never replace a concurrent build or a user's saves.
        os.link(disk, image)
    print("Created local HMCL test image", image)


def qemu_command(image: Path, audio: str) -> list[str]:
    # No network adapter or forwarded ports. Both desktops use the same VirtIO GPU.
    return [
        "qemu-system-x86_64", "-machine", "q35", "-accel", "kvm", "-cpu", "host", "-smp", "4", "-m", "4608",
        "-bios", str(ROOT / "OVMF.fd"), "-display", "sdl,gl=core", "-nic", "none",
        "-drive", "if=none,id=system,format=raw,file=" + str(image).replace(",", ",,") + ",cache=writeback",
        "-device", "ahci,id=ahci", "-device", "ide-hd,bus=ahci.0,drive=system,bootindex=0",
        "-vga", "none", "-device", "virtio-vga-gl", "-device", "virtio-rng-pci",
        "-audiodev", audio + ",id=snd0", "-device", "ich9-intel-hda",
        "-device", ninja_build.qemu_hda_codec() + ",audiodev=snd0",
    ]


def run(image: Path) -> None:
    if not image.is_file():
        raise FileNotFoundError(image)
    os.environ["SUDO"] = "0"
    if os.environ.get("DISPLAY"):
        os.environ.setdefault("SDL_VIDEODRIVER", "x11")
    backend = os.environ.get("AUDIO_BACKEND", "auto")
    if backend == "auto":
        backend, env = ninja_build.auto_qemu_audio()
        os.environ.update(env)
    subprocess.run(qemu_command(image, backend), check=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("fetch", help="download pinned runtime inputs")
    commands.add_parser("build", help="assemble from local inputs").add_argument("--image", type=Path, required=True)
    commands.add_parser("run", help="boot an offline KVM/VirGL guest").add_argument("--image", type=Path, required=True)
    args = parser.parse_args()
    ninja_build.require_unlocked(ROOT)
    # Resolve the caller's output before anchoring all relative cache paths to this checkout.
    if args.command != "fetch":
        args.image = args.image.absolute()
    os.chdir(ROOT)
    if args.command == "run":
        run(args.image)
        return
    lock = load_lock()
    gtk = gtk_lock()
    if args.command == "fetch":
        fetch(lock, gtk)
    else:
        build(args.image, lock, gtk)


if __name__ == "__main__":
    main()
