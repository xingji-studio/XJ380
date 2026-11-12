#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check the resident UEFI package budget before creating an installer ISO.

The format supports larger archives than the boot path. Read the boot/kernel
handoff header rather than maintaining a second, potentially divergent limit.
Only sizes and format headers are inspected here; the kernel validates records.
"""
import argparse
from pathlib import Path
import re
import struct
import sys


LIMITS_HEADER = Path(__file__).resolve().parents[1] / "include/efi/installer_handoff.h"
FAT32_FILE_MAX = (1 << 32) - 1


def read_limits(header=LIMITS_HEADER):
    source = Path(header).read_text(encoding="utf-8")
    limits = []
    for name in ("XJ_INSTALLER_PACKAGE_MAX", "XJ_INSTALLER_PACKAGES_MAX"):
        match = re.search(r"^#define\s+" + name + r"\s+([0-9]+)ULL\s*$", source, re.M)
        if not match or not int(match[1]):
            raise ValueError(f"cannot read {name} as a positive decimal byte limit from {header}")
        limits.append(int(match[1]))
    return tuple(limits)


def check_payloads(root, system, header=LIMITS_HEADER):
    maximum, combined_maximum = read_limits(header)
    paths = (Path(root), Path(system))
    sizes = []
    for path in paths:
        if not path.is_file():
            raise ValueError(f"missing installer package: {path}")
        size = path.stat().st_size
        if not size:
            raise ValueError(f"empty installer package: {path} (0 bytes)")
        if size > maximum:
            raise ValueError(f"installer package too large: {path}: {size} bytes; "
                             f"loader per-package limit is {maximum} bytes")
        if size > FAT32_FILE_MAX:
            raise ValueError(f"installer package exceeds FAT32 single-file limit: {path}: {size} bytes; "
                             f"boot image limit is {FAT32_FILE_MAX} bytes (4 GiB - 1)")
        sizes.append(size)
    total = sum(sizes)
    if total > combined_maximum:
        raise ValueError(f"installer packages total {total} bytes; "
                         f"loader combined limit is {combined_maximum} bytes "
                         f"({paths[0]}: {sizes[0]}, {paths[1]}: {sizes[1]})")
    for index, path in enumerate(paths):
        with path.open("rb") as stream:
            magic = stream.read(8)
        if magic == b"XJPAK10\0":
            minimum = 16
        elif index == 1 and magic == b"XJPAK20\0":
            minimum = 64
        elif index == 1 and magic == b"XJDUAL01":
            minimum = 64
            with path.open("rb") as stream:
                header_bytes = stream.read(64)
                if len(header_bytes) != 64:
                    raise ValueError(f"truncated dual payload header: {path}")
                _, version, offset, ext4_bytes, fat_offset, fat_bytes, reserved = \
                    struct.unpack("<8sQQQQQ16s", header_bytes)
                if (version != 1 or offset != 64 or ext4_bytes < 64 or fat_bytes < 16 or
                        fat_offset != 64 + ext4_bytes or fat_offset + fat_bytes != sizes[index] or any(reserved)):
                    raise ValueError(f"invalid dual payload spans: {path}")
                if stream.read(8) != b"XJPAK20\0":
                    raise ValueError(f"dual ext4 payload is not PAK2: {path}")
                stream.seek(fat_offset)
                if stream.read(8) != b"XJPAK10\0":
                    raise ValueError(f"dual FAT32 payload is not PAK1: {path}")
        else:
            expected = "PAK1" if index == 0 else "PAK1, PAK2 or dual payload"
            raise ValueError(f"unsupported installer package header: {path}; expected {expected}")
        if sizes[index] < minimum:
            raise ValueError(f"truncated installer package header: {path}: {sizes[index]} bytes; "
                             f"expected at least {minimum}")
    return tuple(sizes)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("installer_root", type=Path)
    parser.add_argument("system_payload", type=Path)
    args = parser.parse_args()
    try:
        root_bytes, system_bytes = check_payloads(args.installer_root, args.system_payload)
    except (OSError, ValueError) as error:
        print(f"installer ISO preflight failed: {error}", file=sys.stderr)
        return 1
    print(f"Installer payload preflight: root={root_bytes} bytes, system={system_bytes} bytes, "
          f"total={root_bytes + system_bytes} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
