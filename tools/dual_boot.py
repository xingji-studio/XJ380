#!/usr/bin/env python3
"""Opt-in XJ380 BIOS + EFI build. The normal kernel, loader and ISO stay separate."""
from pathlib import Path
import os
import re
import secrets
import shutil
import struct
import subprocess
import tempfile
import zlib

OUT = Path("out/dual")
ISO = OUT / "XJ380-installer-dual.iso"
BOOT_FILES = ("installer-kernel.elf", "installer-root.pak", "system-index.pak")


def emit(n, objects, boot_headers, image_deps, complete_inputs, installer_inputs):
    n.comment("Optional BIOS + UEFI installation media")
    n.rule("bios_asm", "mkdir -p out/dual && nasm -f $format $in -o $out", "BIOS ASM $in")
    n.rule("bios_c", "mkdir -p out/dual && $cc -std=c11 -Os -ffreestanding -nostdinc -nostdlib -m64 "
           "-mno-red-zone -mgeneral-regs-only -fno-stack-protector -fno-pic -fno-pie -fshort-wchar "
           "-Iboot/include -DXJ_DUAL_BOOT -Wall -Wextra -Werror -MMD -MF $out.d -c $in -o $out",
           "BIOS CC $in", depfile="$out.d")
    n.rule("bios_link", "$ld -T boot/bios/loader.ld --oformat binary -o $out $in && truncate -s 32768 $out",
           "BIOS LD $out")
    n.build(OUT / "entry.o", "bios_asm", "boot/bios/entry.asm", variables={"format": "elf64"})
    n.build(OUT / "loader.o", "bios_c", "boot/bios/loader.c", implicit=["kernel/build_config.h"])
    n.build(OUT / "stage.bin", "bios_link", [OUT / "entry.o", OUT / "loader.o"], implicit=["boot/bios/loader.ld"])
    n.build(OUT / "mbr.bin", "bios_asm", "boot/bios/mbr.asm", variables={"format": "bin"})
    n.build(OUT / "BOOTX64.efi", "boot", ["boot/bootx64.c", "boot/bootlib.c"],
            implicit=[*boot_headers, "boot/bios/efi_storage.inc", "include/efi/bios_boot.h"],
            variables={"boot_c_flags": "$BOOT_C_FLAGS -DXJ_DUAL_BOOT"})
    # Recompile only extension points. All other object files and linker
    # settings, including allocator wrapping, are shared with the normal build.
    overrides = {
        "driver/block_source", "driver/nvme/driver", "driver/fs/partition", "driver/fs/ext4/ext4", "driver/fs/fatfs/fatfs",
        "kernel/installer/session_runtime", "kernel/installer/partition_runtime", "kernel/installer/partition_table",
        "kernel/installer/factory", "kernel/installer/esp_verify", "kernel/installer/efi_boot_runtime", "kmod/xhci/xhci",
    }
    kernel = []
    for obj in objects:
        if obj in {Path("out/OpenXJ380") / (name + ".o") for name in overrides}:
            src = obj.relative_to("out").with_suffix(".cpp")
            obj = OUT / obj.relative_to("out")
            n.build(obj, "root_cxx", src, implicit=["OpenXJ380/kernel/build_settings.h", "kernel/build_config.h"],
                    variables={"cpp_flags": "$CPP_FLAGS -DXJ_DUAL_BOOT"})
        kernel.append(obj)
    for name in ("mbr", "stage"):
        binary = OUT / (name + ".bin")
        obj = OUT / (name + ".o")
        n.build(obj, "objcopy_bin", binary, variables={"bin_input": binary.as_posix()})
        kernel.append(obj)
    n.build(OUT / "kernel.krl", "kernel_link", [*kernel, "liballoc-x86_64.a"], implicit=["OpenXJ380/linker.ld"])
    system_pak = OUT / "system-payload.pak"
    n.rule("dual_system", "python3 -B tools/dual_boot.py system", "STAGE dual installer system")
    n.build(system_pak, "dual_system", image_deps,
            implicit=["tools/dual_boot.py", "tools/ninja_build.py", "resources/activept.cfk",
                      "resources/星星点灯.mp3", "docs/GRAPHICS_PERFORMANCE.md", *complete_inputs])
    n.rule("dual_root", "python3 -B tools/dual_boot.py root", "STAGE dual installer RAM root")
    n.build(OUT / "installer-root.pak", "dual_root", [*image_deps, OUT / "installer.elf"],
            implicit=["tools/dual_boot.py", "tools/ninja_build.py", "tools/make_pak.py",
                      "resources/activept.cfk", "resources/星星点灯.mp3"])
    n.rule("dual_iso", "python3 -B tools/dual_boot.py iso $pak", "ISO $out")
    n.build(ISO, "dual_iso", [OUT / "installer-root.pak", OUT / "kernel.krl", OUT / "BOOTX64.efi", system_pak],
            implicit=["tools/dual_boot.py", *installer_inputs, OUT / "mbr.bin", OUT / "stage.bin"],
            variables={"pak": system_pak.as_posix()})
    n.build("installer.dual.iso", "phony", ISO)


def layout(image):
    result = subprocess.run(["xorriso", "-indev", str(image), "-find", "/", "-type", "f", "-exec", "report_lba"],
                            check=True, stdout=subprocess.PIPE, text=True)
    files = {}
    for line in result.stdout.splitlines():
        match = re.fullmatch(r"File data lba:\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*'/(.*)'", line)
        if match:
            extent, block, blocks, size = map(int, match.groups()[:4])
            name = match.group(5)
            if name in files or extent != 0 or size > blocks * 2048:
                raise ValueError(f"fragmented or ambiguous ISO extent: {name}")
            files[name] = block, size
    return files


def master(image, root):
    files = layout(image)
    lba, length = files["boot/bios.img"]
    stage = (OUT / "stage.bin").read_bytes()
    header = bytearray((OUT / "mbr.bin").read_bytes())
    if len(header) != 440 or header[2:10] != b"XJBIOS01" or len(stage) != 32768 or length != 2048 + len(stage):
        raise ValueError("inconsistent BIOS bootstrap")
    header[68:84] = secrets.token_bytes(16)
    struct.pack_into("<H", header, 84, sum(struct.unpack("<16384H", stage)) & 0xffff)
    with image.open("r+b") as stream:
        original = stream.read(1024)
        if any(original[:440]) or original[450] != 0xee or original[510:520] != b"\x55\xaaEFI PART":
            raise ValueError("unexpected ISO system area")
        for i, file in enumerate(BOOT_FILES):
            name = f"installer/{file}"
            block, size = files[name]
            stream.seek(block * 2048)
            data = stream.read(size)
            if not size or data != (root / name).read_bytes():
                raise ValueError(f"inconsistent BIOS boot file: {name}")
            struct.pack_into("<III", header, 32 + 12 * i, block, size, zlib.crc32(data))
        for offset, sector in ((lba * 2048, 2048), (0, 512)):
            struct.pack_into("<HQ", header, 10, sector, (lba + 1) * (2048 // sector))
            stream.seek(offset)
            stream.write(header)
        stream.seek(lba * 2048 + 2048)
        if stream.read(len(stage)) != stage:
            raise ValueError("invalid BIOS stage two")
        stream.seek(440)
        if stream.read(584) != original[440:]:
            raise ValueError("BIOS bootstrap damaged GPT")
        stream.flush()
        os.fsync(stream.fileno())


def build(system_pak):
    with tempfile.TemporaryDirectory(prefix="xj380-dual-") as work:
        root = Path(work) / "iso"
        boot = Path(work) / "boot"
        vendor = boot / "EFI/XJ380"
        vendor.mkdir(parents=True)
        for source, destination in [("kernel.krl", "kernel.krl"), ("BOOTX64.efi", "BOOTX64.EFI")]:
            shutil.copyfile(OUT / source, vendor / destination)
        with tempfile.TemporaryDirectory(dir=OUT) as destination:
            image = Path(destination) / "XJ380-installer.iso"
            subprocess.run(["sh", str(Path("tools/make_installer_iso.sh").resolve()), str(root),
                            str(OUT.resolve() / "BOOTX64.efi"), str(OUT.resolve() / "kernel.krl"),
                            str(OUT.resolve() / "installer-root.pak"), str(Path(system_pak).resolve()), str(boot)],
                           check=True, cwd=destination, env={**os.environ, "WINE_INSTALLER": "complete",
                                                          "XJ_DUAL_BIOS_STAGE": str(OUT.resolve() / "stage.bin")})
            master(image, root)
            image.replace(ISO)


if __name__ == "__main__":
    import sys
    import ninja_build
    from build_guard import require_unlocked
    require_unlocked(Path.cwd())
    if sys.argv[1:] == ["root"]:
        with tempfile.TemporaryDirectory(prefix="xj380-dual-root-") as work:
            ninja_build.installer_root_stage(root_path=Path(work) / "root", output_path=OUT / "installer-root.pak",
                                             installer_app="dual/installer.elf")
    elif sys.argv[1:] == ["system"]:
        with tempfile.TemporaryDirectory(prefix="xj380-dual-system-") as work:
            ninja_build.installer_system_stage(root_path=Path(work) / "root", boot_path=Path(work) / "boot",
                                               output_path=OUT / "system-payload.pak")
    elif len(sys.argv) == 3 and sys.argv[1] == "iso":
        build(sys.argv[2])
    else:
        raise SystemExit("usage: dual_boot.py root | system | iso SYSTEM_PAK")
