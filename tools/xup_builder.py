#!/usr/bin/env python3
"""Build XJ380 incremental update packages.

The package consists of a 24-byte XUP header followed by a raw 7z stream.
Only files explicitly passed with ``--delete`` are represented by empty
``<path>.dis`` tombstones. Ordinary files are never removed because they are
absent from the target image.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
from datetime import date
import hashlib
import json
import os
import queue
from pathlib import Path
import re
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import threading
from typing import Iterable


MAGIC = b"7XUP"
HEADER_FORMAT = "<4sIIIII"
HEADER_BYTES = struct.calcsize(HEADER_FORMAT)
LEGACY_HEADER_BYTES = 8
VERSION_JSON_RELATIVE = Path("config/system/system-info.json")
MAX_PATH_BYTES = 4096
MAX_ENTRIES = 262144
# The first published XJ380 image is the cumulative baseline from the
# version catalog. A later release can intentionally change this value when a
# new cumulative series starts.
DEFAULT_CUMULATIVE_MIN_FROM = "1.0.0-20261217"

# These paths contain installation-specific state or user data. The only
# configuration subtree that belongs to a release is /config/system.
MUTABLE_PREFIXES = (
    "users",
    "home",
    "var",
    "run",
    "tmp",
    "proc",
    "sys",
    "dev",
    "mnt",
    "media",
)


@dataclass(frozen=True, order=True)
class XjVersion:
    x3_major: int
    x3_minor: int
    x3_mday: int
    patch: int

    def text(self) -> str:
        if self.x3_mday == 0:
            return f"{self.x3_major}.{self.x3_minor}.0"
        return f"{self.x3_major}.{self.x3_minor}.{self.x3_mday:04d}-{self.patch:02d}"


@dataclass(frozen=True)
class Entry:
    path: str
    kind: str
    digest: str
    mode: int
    link: str = ""


def crc32c(data: bytes) -> int:
    value = 0xFFFFFFFF
    for byte in data:
        value ^= byte
        for _ in range(8):
            value = (value >> 1) ^ (0x82F63B78 if value & 1 else 0)
    return value ^ 0xFFFFFFFF


def validate_release_date(value: int | str) -> int:
    try:
        number = int(value)
    except (TypeError, ValueError) as error:
        raise ValueError("release date must be YYYYMMDD") from error
    if number < 10000101 or number > 99991231:
        raise ValueError("release date must be YYYYMMDD")
    text = f"{number:08d}"
    try:
        date(int(text[:4]), int(text[4:6]), int(text[6:]))
    except ValueError as error:
        raise ValueError("release date is not a valid calendar date") from error
    return number


def validate_version(version: XjVersion) -> XjVersion:
    for name, value in (("x3_major", version.x3_major), ("x3_minor", version.x3_minor),
                        ("x3_mday", version.x3_mday), ("patch", version.patch)):
        if not 0 <= value <= 0xFFFFFFFF:
            raise ValueError(f"{name} must fit uint32_t")
    if version.x3_mday:
        month = version.x3_mday % 100
        if version.x3_mday > 9999 or month < 1 or month > 12:
            raise ValueError("x3_mday must be YYMM with a valid month")
    return version


def parse_system_version(value: object) -> XjVersion:
    text = str(value).strip()
    match = re.fullmatch(r"([0-9]+)\.([0-9]+)\.([0-9]+)(?:-([0-9]+))?", text)
    if not match:
        raise ValueError(f"system_version must be X.X.YYMM-VV: {value!r}")
    mday_text = match.group(3)
    if mday_text != "0" and len(mday_text) != 4:
        raise ValueError(f"system_version must use a four-digit YYMM component: {value!r}")
    # The first Singularity release used X.X.0-YYYYMMDD.  Its date suffix is
    # release metadata rather than the new -VV patch component.  Normalize it
    # to the legacy X.X.0 ordering so all newer X.X.YYMM-VV releases compare
    # above it.
    if mday_text == "0" and match.group(4) is not None:
        legacy_date = validate_release_date(match.group(4))
        del legacy_date
        return validate_version(XjVersion(int(match.group(1)), int(match.group(2)), 0, 0))
    if mday_text != "0" and int(mday_text) == 0:
        raise ValueError(f"system_version must use a non-zero YYMM component: {value!r}")
    return validate_version(XjVersion(int(match.group(1)), int(match.group(2)), int(mday_text),
                                     int(match.group(4) or "0")))


def relative_path(path: Path) -> str:
    value = path.as_posix().replace("\\", "/")
    while value.startswith("./"):
        value = value[2:]
    if not value or value.startswith("/") or "\0" in value or ":" in value:
        raise ValueError(f"invalid relative path: {value!r}")
    components = value.split("/")
    if any(not component or component in (".", "..") for component in components):
        raise ValueError(f"invalid relative path: {value!r}")
    if len(value.encode()) > MAX_PATH_BYTES:
        raise ValueError(f"path is too long: {value}")
    return value


def update_path_allowed(path: str) -> bool:
    path = relative_path(Path(path))
    first, _, rest = path.partition("/")
    if first in MUTABLE_PREFIXES:
        return False
    if first == "config":
        return rest == "system" or rest.startswith("system/")
    # The root binding is generated for the current disk and must never be
    # copied from another image.
    if path == "EFI/XJ380/root.bin":
        return False
    return True


def file_digest(path: Path, info: os.stat_result) -> str:
    digest = hashlib.sha256()
    if stat.S_ISLNK(info.st_mode):
        digest.update(b"symlink\0")
        digest.update(os.readlink(path).encode())
    elif stat.S_ISREG(info.st_mode):
        digest.update(b"file\0")
        with path.open("rb") as stream:
            while chunk := stream.read(1024 * 1024):
                digest.update(chunk)
    else:
        digest.update(b"directory\0")
    return digest.hexdigest()


def walk_tree(root: Path) -> dict[str, Entry]:
    if not root.is_dir():
        raise ValueError(f"source root is not a directory: {root}")
    result: dict[str, Entry] = {}
    count = 0
    for path in sorted(root.rglob("*"), key=lambda item: item.as_posix()):
        rel = relative_path(path.relative_to(root))
        if not update_path_allowed(rel):
            continue
        info = path.lstat()
        if stat.S_ISREG(info.st_mode):
            kind = "file"
        elif stat.S_ISLNK(info.st_mode):
            kind = "symlink"
        elif stat.S_ISDIR(info.st_mode):
            kind = "directory"
        else:
            raise ValueError(f"unsupported source entry: {rel}")
        result[rel] = Entry(rel, kind, file_digest(path, info), stat.S_IMODE(info.st_mode),
                            os.readlink(path) if kind == "symlink" else "")
        count += 1
        if count > MAX_ENTRIES:
            raise ValueError("source tree contains too many entries")
    return result


def read_version_metadata(root: Path) -> tuple[XjVersion, int]:
    metadata = root / VERSION_JSON_RELATIVE
    try:
        values = json.loads(metadata.read_text(encoding="utf-8"))
        version = parse_system_version(values["system_version"])
        release_date = validate_release_date(values["system_release_date"])
    except (OSError, KeyError, TypeError, ValueError, json.JSONDecodeError) as error:
        raise ValueError(f"cannot read system version metadata from {root}") from error
    return version, release_date


def find_7z() -> str:
    for name in ("7z", "7zz", "7za", "7z.exe"):
        found = shutil.which(name)
        if found:
            return found
    raise ValueError("7z/7zz is required to unpack images and create .xup files")


def decode_pak2(source: Path, destination: Path) -> None:
    """Decode the PAK2 system payload used by the XJ380 installer ISO."""
    data = source.read_bytes()
    header_format = "<8sIIQQQQIII"
    header_size = struct.calcsize(header_format)
    if len(data) < 64:
        raise ValueError(f"PAK2 is truncated: {source}")
    magic, version, declared_header, total, count, _, _, _, _, body_checksum = \
        struct.unpack_from(header_format, data)
    header_checksum = struct.unpack_from("<I", data, 60)[0]
    if magic != b"XJPAK20\0" or version != 2 or declared_header != 64 or total != len(data) or \
            crc32c(data[:60]) != header_checksum or crc32c(data[64:]) != body_checksum:
        raise ValueError(f"invalid PAK2 header: {source}")
    record_format = "<QIHHQQIIIIqII"
    record_size = struct.calcsize(record_format)
    offset = 64
    pending_hardlinks: list[tuple[Path, Path, int]] = []
    if count > MAX_ENTRIES:
        raise ValueError("PAK2 contains too many records")
    for _ in range(count):
        if offset + record_size > len(data):
            raise ValueError("PAK2 record header is truncated")
        record_end, path_bytes, kind, _, _, payload_bytes, mode, _, _, _, _, attrs_bytes, _ = \
            struct.unpack_from(record_format, data, offset)
        if record_end < record_size or offset + record_end > len(data) or path_bytes == 0:
            raise ValueError("invalid PAK2 record size")
        body = offset + record_size
        raw_path = data[body:body + path_bytes]
        raw_payload = data[body + path_bytes:body + path_bytes + payload_bytes]
        try:
            name = raw_path.decode("utf-8")
        except UnicodeDecodeError as error:
            raise ValueError("PAK2 path is not UTF-8") from error
        if not name.startswith("/"):
            raise ValueError("PAK2 path is not absolute")
        rel = relative_path(Path(name[1:])) if name != "/" else ""
        target = destination / rel if rel else destination
        if name != "/":
            target.parent.mkdir(parents=True, exist_ok=True)
        if kind == 1:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(raw_payload)
            os.chmod(target, mode & 0o7777)
        elif kind == 2:
            target.mkdir(parents=True, exist_ok=True)
            os.chmod(target, mode & 0o7777)
        elif kind == 3:
            link = raw_payload.decode("utf-8")
            if not link or "\0" in link:
                raise ValueError(f"invalid PAK2 symlink: {name}")
            try:
                target.symlink_to(link)
            except (OSError, NotImplementedError) as error:
                raise ValueError("the host cannot create installer symlinks") from error
        elif kind == 4:
            pending_hardlinks.append((target, destination / raw_payload.decode("utf-8").lstrip("/"), mode))
        else:
            raise ValueError(f"unsupported PAK2 record kind: {kind}")
        if record_end < record_size + path_bytes + payload_bytes + attrs_bytes:
            raise ValueError("PAK2 record payload is truncated")
        offset += record_end
    if offset != len(data):
        raise ValueError("PAK2 has trailing bytes after its records")
    for target, source_path, _ in pending_hardlinks:
        if not source_path.is_file():
            raise ValueError(f"PAK2 hardlink target is missing: {source_path}")
        try:
            target.hardlink_to(source_path)
        except (OSError, NotImplementedError):
            shutil.copyfile(source_path, target)


def locate_extracted_root(folder: Path, work: Path) -> Path:
    candidates = [folder, *sorted((path for path in folder.rglob("*") if path.is_dir()),
                                  key=lambda item: len(item.parts))]
    for candidate in candidates:
        if (candidate / VERSION_JSON_RELATIVE).is_file():
            return candidate
    payloads = list(folder.rglob("system-payload.pak"))
    if payloads:
        reconstructed = work / "system-root"
        reconstructed.mkdir()
        decode_pak2(payloads[0], reconstructed)
        boot = payloads[0].parent / "boot-files/EFI/XJ380"
        loader = boot / "BOOTX64.EFI"
        kernel = boot / "kernel.krl"
        if loader.is_file():
            destination = reconstructed / "EFI/BOOT/BOOTX64.EFI"
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(loader, destination)
        if kernel.is_file():
            destination = reconstructed / "system/kernel.krl"
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(kernel, destination)
        return reconstructed
    raise ValueError(f"cannot find an XJ380 system tree in {folder}")


def materialize_source(source: Path, work: Path) -> Path:
    source = source.expanduser().resolve()
    if source.is_dir():
        return source
    if not source.is_file():
        raise ValueError(f"source does not exist: {source}")
    with source.open("rb") as probe:
        is_pak2 = source.suffix.lower() == ".pak" and probe.read(8) == b"XJPAK20\0"
    if is_pak2:
        reconstructed = work / "system-root"
        reconstructed.mkdir(parents=True)
        decode_pak2(source, reconstructed)
        return reconstructed
    extracted = work / "extracted"
    extracted.mkdir()
    tool = find_7z()
    command = [tool, "x", "-y", f"-o{extracted}", str(source)]
    completed = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if completed.returncode:
        raise ValueError(f"7z could not unpack {source}\n{completed.stdout[-2000:]}")
    return locate_extracted_root(extracted, work)


def copy_entry(source_root: Path, relative: str, destination_root: Path) -> None:
    source = source_root / relative
    destination = destination_root / relative
    info = source.lstat()
    destination.parent.mkdir(parents=True, exist_ok=True)
    if stat.S_ISDIR(info.st_mode):
        destination.mkdir(parents=True, exist_ok=True)
        os.chmod(destination, stat.S_IMODE(info.st_mode))
    elif stat.S_ISREG(info.st_mode):
        shutil.copyfile(source, destination)
        os.chmod(destination, stat.S_IMODE(info.st_mode))
    elif stat.S_ISLNK(info.st_mode):
        destination.unlink(missing_ok=True)
        destination.symlink_to(os.readlink(source))
    else:
        raise ValueError(f"unsupported update entry: {relative}")


def diff_entries(base: dict[str, Entry], target: dict[str, Entry]) -> tuple[list[str], list[str]]:
    changed = []
    candidates = []
    for path, entry in target.items():
        if base.get(path) != entry:
            changed.append(path)
    for path, entry in base.items():
        if path not in target and entry.kind != "directory":
            candidates.append(path)
    return sorted(changed), sorted(candidates)


def create_archive(staging: Path, output: Path) -> None:
    tool = find_7z()
    entries = [path.relative_to(staging).as_posix() for path in staging.rglob("*")]
    if not entries:
        raise ValueError("the update package contains no changed files")
    with tempfile.NamedTemporaryFile("w", encoding="utf-8", suffix=".lst", delete=False) as listing:
        listing_path = Path(listing.name)
        listing.write("\n".join(entries) + "\n")
    try:
        command = [tool, "a", "-t7z", "-mx=9", "-snl", "-scsUTF-8", str(output), f"@{listing_path}"]
        completed = subprocess.run(command, cwd=staging, stdout=subprocess.PIPE,
                                   stderr=subprocess.STDOUT, text=True)
        if completed.returncode:
            raise ValueError(f"7z could not create the update package\n{completed.stdout[-2000:]}")
    finally:
        listing_path.unlink(missing_ok=True)


def build_xup(
    base: Path,
    target: Path,
    output: Path,
    deletes: Iterable[str] = (),
    cumulative_min_from: str | None = None,
) -> dict[str, object]:
    output = output.expanduser().resolve()
    if output.exists() and output.is_dir():
        raise ValueError("output must be a regular file")
    with tempfile.TemporaryDirectory(prefix="xj380-xup-") as temporary:
        work = Path(temporary)
        base_root = materialize_source(base, work / "base")
        target_root = materialize_source(target, work / "target")
        base_version, base_release_date = read_version_metadata(base_root)
        target_version, target_release_date = read_version_metadata(target_root)
        if target_version.x3_mday == 0:
            raise ValueError("target system_version must use the new X.X.YYMM-VV format")
        if target_version <= base_version:
            raise ValueError(f"target version {target_version.text()} must be newer than base {base_version.text()}")
        # Every package published through this builder is cumulative. The
        # selected base denotes the minimum supported installation version.
        # --min-from lets a release pipeline assert that policy explicitly.
        minimum_version = parse_system_version(cumulative_min_from or DEFAULT_CUMULATIVE_MIN_FROM)
        if minimum_version != base_version:
            raise ValueError(
                "cumulative package base must match the declared minimum "
                f"({base_version.text()} != {minimum_version.text()})"
            )
        base_entries = walk_tree(base_root)
        target_entries = walk_tree(target_root)
        changed, candidates = diff_entries(base_entries, target_entries)
        selected = []
        for value in deletes:
            rel = relative_path(Path(value))
            if not update_path_allowed(rel):
                raise ValueError(f"deletion is outside the update scope: {rel}")
            if rel not in base_entries or base_entries[rel].kind == "directory":
                raise ValueError(f"cannot explicitly delete a missing directory: {rel}")
            if rel in target_entries:
                raise ValueError(f"target still contains explicitly deleted file: {rel}")
            selected.append(rel)
        selected = sorted(set(selected))
        staging = work / "staging"
        staging.mkdir()
        for rel in changed:
            copy_entry(target_root, rel, staging)
        for rel in selected:
            marker = staging / f"{rel}.dis"
            if marker.exists():
                raise ValueError(f"delete marker collides with a changed file: {rel}.dis")
            marker.parent.mkdir(parents=True, exist_ok=True)
            marker.touch()
        archive = work / "payload.7z"
        create_archive(staging, archive)
        output.parent.mkdir(parents=True, exist_ok=True)
        temporary_output = output.with_name(f".{output.name}.tmp-{os.getpid()}")
        temporary_output.write_bytes(struct.pack(HEADER_FORMAT, MAGIC, target_release_date,
                                                 target_version.x3_major, target_version.x3_minor,
                                                 target_version.x3_mday, target_version.patch) + archive.read_bytes())
        os.replace(temporary_output, output)
        return {"base": base_version.text(), "min_from": minimum_version.text(),
                "cumulative": True, "target": target_version.text(),
                "base_release_date": base_release_date, "target_release_date": target_release_date,
                "changed": changed, "delete_candidates": candidates, "deleted": selected,
                "output": str(output)}


def run_gui() -> int:
    try:
        import tkinter as tk
        from tkinter import filedialog, messagebox, ttk
    except ImportError as error:
        print(f"Tk is unavailable: {error}", file=sys.stderr)
        return 2

    try:
        root = tk.Tk()
    except tk.TclError as error:
        print(f"Tk is unavailable: {error}", file=sys.stderr)
        return 2

    root.title("XJ380 XUP 增量更新包生成器")
    root.geometry("940x720")
    root.minsize(800, 600)
    root.columnconfigure(0, weight=1)
    root.rowconfigure(0, weight=1)

    base_var = tk.StringVar()
    target_var = tk.StringVar()
    output_var = tk.StringVar()
    status_var = tk.StringVar(value="请选择基座和目标安装镜像，然后分析差异。")
    base_version_var = tk.StringVar(value="基座版本  未分析")
    target_version_var = tk.StringVar(value="目标版本  未分析")
    summary_var = tk.StringVar(value="变更文件  未分析    删除候选  未分析")
    analysis_result: dict[str, object] | None = None
    busy = False
    closing = False
    task_queue: queue.Queue[tuple[bool, object]] = queue.Queue()

    content = ttk.Frame(root, padding=18)
    content.grid(row=0, column=0, sticky="nsew")
    content.columnconfigure(1, weight=1)
    content.rowconfigure(5, weight=1)

    ttk.Label(content, text="XJ380 XUP 增量更新包生成器", font=("TkDefaultFont", 16, "bold")).grid(
        row=0, column=0, columnspan=4, sticky="w", pady=(0, 4))
    ttk.Label(content, text="选择两个安装镜像或已经拆出的系统根目录，分析差异后生成 .xup 文件。",
              foreground="#555555").grid(row=1, column=0, columnspan=4, sticky="w", pady=(0, 16))

    def choose_directory(variable: tk.StringVar, title: str) -> None:
        selected = filedialog.askdirectory(title=title, parent=root)
        if selected:
            variable.set(selected)

    def choose_image(variable: tk.StringVar, title: str) -> None:
        selected = filedialog.askopenfilename(
            title=title,
            parent=root,
            filetypes=[("XJ380 安装镜像", "*.iso *.img *.pak"), ("所有文件", "*")],
        )
        if selected:
            variable.set(selected)

    def add_source_row(row: int, label: str, variable: tk.StringVar) -> None:
        ttk.Label(content, text=label, width=14).grid(row=row, column=0, sticky="w", padx=(0, 8), pady=5)
        entry = ttk.Entry(content, textvariable=variable)
        entry.grid(row=row, column=1, columnspan=2, sticky="ew", pady=5)
        ttk.Button(content, text="选择目录", command=lambda: choose_directory(variable, label + "目录")).grid(
            row=row, column=3, sticky="ew", padx=(8, 0), pady=5)
        ttk.Button(content, text="选择镜像", command=lambda: choose_image(variable, label + "镜像")).grid(
            row=row + 1, column=3, sticky="ew", padx=(8, 0), pady=(0, 5))

    add_source_row(2, "基座安装镜像", base_var)
    add_source_row(4, "目标安装镜像", target_var)

    ttk.Label(content, text="输出文件", width=14).grid(row=6, column=0, sticky="w", padx=(0, 8), pady=5)
    ttk.Entry(content, textvariable=output_var).grid(row=6, column=1, columnspan=2, sticky="ew", pady=5)

    def choose_output() -> None:
        selected = filedialog.asksaveasfilename(
            title="保存 XUP 更新包",
            parent=root,
            defaultextension=".xup",
            filetypes=[("XJ380 更新包", "*.xup"), ("所有文件", "*")],
        )
        if selected:
            output_var.set(selected)

    ttk.Button(content, text="选择输出文件", command=choose_output).grid(
        row=6, column=3, sticky="ew", padx=(8, 0), pady=5)

    version_frame = ttk.Frame(content)
    version_frame.grid(row=7, column=0, columnspan=4, sticky="ew", pady=(12, 6))
    version_frame.columnconfigure(0, weight=1)
    version_frame.columnconfigure(1, weight=1)
    ttk.Label(version_frame, textvariable=base_version_var).grid(row=0, column=0, sticky="w")
    ttk.Label(version_frame, textvariable=target_version_var).grid(row=0, column=1, sticky="w")
    ttk.Label(version_frame, text=f"累计包最低基座 = {DEFAULT_CUMULATIVE_MIN_FROM}", foreground="#245a8d").grid(
        row=1, column=0, columnspan=2, sticky="w", pady=(4, 0))

    candidate_frame = ttk.LabelFrame(content, text="显式删除文件（可选）", padding=8)
    candidate_frame.grid(row=8, column=0, columnspan=4, sticky="nsew", pady=(6, 6))
    candidate_frame.columnconfigure(0, weight=1)
    candidate_frame.rowconfigure(1, weight=1)
    ttk.Label(candidate_frame, text="只会删除选中的差异候选。其他文件缺失不会自动删除。",
              foreground="#555555").grid(row=0, column=0, columnspan=3, sticky="w", pady=(0, 5))
    candidate_list = tk.Listbox(candidate_frame, selectmode=tk.EXTENDED, exportselection=False, height=8)
    candidate_list.grid(row=1, column=0, sticky="nsew")
    candidate_scroll = ttk.Scrollbar(candidate_frame, orient="vertical", command=candidate_list.yview)
    candidate_scroll.grid(row=1, column=1, sticky="ns")
    candidate_list.configure(yscrollcommand=candidate_scroll.set)
    candidate_buttons = ttk.Frame(candidate_frame)
    candidate_buttons.grid(row=1, column=2, sticky="ns", padx=(8, 0))
    ttk.Button(candidate_buttons, text="全选候选", command=lambda: candidate_list.select_set(0, tk.END)).pack(fill="x")
    ttk.Button(candidate_buttons, text="清除选择", command=lambda: candidate_list.selection_clear(0, tk.END)).pack(
        fill="x", pady=(6, 0))

    ttk.Label(candidate_frame, text="其他删除路径（每行一个，可留空）").grid(
        row=2, column=0, columnspan=3, sticky="w", pady=(10, 4))
    manual_delete = tk.Text(candidate_frame, height=3, wrap="none")
    manual_delete.grid(row=3, column=0, columnspan=3, sticky="ew")

    ttk.Label(content, textvariable=summary_var).grid(row=9, column=0, columnspan=4, sticky="w", pady=(6, 0))
    ttk.Label(content, textvariable=status_var, foreground="#245a8d", wraplength=880).grid(
        row=10, column=0, columnspan=4, sticky="w", pady=(6, 8))
    action_frame = ttk.Frame(content)
    action_frame.grid(row=11, column=0, columnspan=4, sticky="e")
    analyze_button = ttk.Button(action_frame, text="分析差异")
    analyze_button.pack(side="left", padx=(0, 8))
    generate_button = ttk.Button(action_frame, text="生成 XUP", state="disabled")
    generate_button.pack(side="left", padx=(0, 8))
    close_button = ttk.Button(action_frame, text="关闭", command=root.destroy)
    close_button.pack(side="left")

    def set_busy(value: bool) -> None:
        nonlocal busy
        busy = value
        state = "disabled" if value else "normal"
        analyze_button.configure(state=state)
        generate_button.configure(state="disabled" if value or analysis_result is None else "normal")
        close_button.configure(state="disabled" if value else "normal")

    def clear_analysis(*_args: object) -> None:
        nonlocal analysis_result
        if busy:
            return
        analysis_result = None
        base_version_var.set("基座版本  未分析")
        target_version_var.set("目标版本  未分析")
        summary_var.set("变更文件  未分析    删除候选  未分析")
        candidate_list.delete(0, tk.END)
        generate_button.configure(state="disabled")

    base_var.trace_add("write", clear_analysis)
    target_var.trace_add("write", clear_analysis)

    def start_task(function, success, action: str) -> None:
        set_busy(True)
        status_var.set(action)

        def worker() -> None:
            try:
                task_queue.put((True, function()))
            except Exception as error:  # GUI reports the original error on the main thread.
                task_queue.put((False, error))

        threading.Thread(target=worker, daemon=True).start()

        def poll() -> None:
            if closing:
                return
            try:
                ok, payload = task_queue.get_nowait()
            except queue.Empty:
                root.after(100, poll)
                return
            set_busy(False)
            if not ok:
                status_var.set("操作失败")
                messagebox.showerror("XJ380 XUP", str(payload), parent=root)
                return
            success(payload)

        root.after(100, poll)

    def analyze() -> None:
        base_text = base_var.get().strip()
        target_text = target_var.get().strip()
        if not base_text or not target_text:
            messagebox.showerror("XJ380 XUP", "请选择基座和目标安装镜像。", parent=root)
            return
        base = Path(base_text)
        target = Path(target_text)
        if not base.exists() or not target.exists():
            messagebox.showerror("XJ380 XUP", "基座或目标路径不存在。", parent=root)
            return

        def task() -> dict[str, object]:
            with tempfile.TemporaryDirectory(prefix="xj380-xup-preview-") as temporary:
                work = Path(temporary)
                base_root = materialize_source(base, work / "base")
                target_root = materialize_source(target, work / "target")
                base_version, _ = read_version_metadata(base_root)
                target_version, _ = read_version_metadata(target_root)
                changed, candidates = diff_entries(walk_tree(base_root), walk_tree(target_root))
                return {"base": base_version.text(), "target": target_version.text(),
                        "changed": changed, "candidates": candidates}

        def completed(result: dict[str, object]) -> None:
            nonlocal analysis_result
            analysis_result = {"base": str(base), "target": str(target), **result}
            base_version_var.set(f"基座版本  {result['base']}")
            target_version_var.set(f"目标版本  {result['target']}")
            changed = result["changed"]
            candidates = result["candidates"]
            candidate_list.delete(0, tk.END)
            for path in candidates:
                candidate_list.insert(tk.END, path)
            summary_var.set(f"变更文件  {len(changed)}    删除候选  {len(candidates)}")
            status_var.set("分析完成。可选择删除候选并生成 XUP。")
            generate_button.configure(state="normal")

        start_task(task, completed, "正在拆包并分析两个安装镜像，请稍候……")

    def selected_deletes() -> list[str]:
        values = [candidate_list.get(index) for index in candidate_list.curselection()]
        values.extend(line.strip() for line in manual_delete.get("1.0", tk.END).splitlines() if line.strip())
        return sorted(set(values))

    def generate() -> None:
        if analysis_result is None:
            messagebox.showerror("XJ380 XUP", "请先分析差异。", parent=root)
            return
        output = output_var.get().strip()
        if not output:
            choose_output()
            output = output_var.get().strip()
        if not output:
            return
        base = Path(str(analysis_result["base"]))
        target = Path(str(analysis_result["target"]))
        deletes = selected_deletes()

        def task() -> dict[str, object]:
            return build_xup(base, target, Path(output), deletes)

        def completed(result: dict[str, object]) -> None:
            status_var.set("生成完成。")
            messagebox.showinfo(
                "XJ380 XUP",
                f"已生成 {result['output']}\n变更文件 {len(result['changed'])}\n显式删除 {len(result['deleted'])}",
                parent=root,
            )

        start_task(task, completed, "正在生成 7z 更新包，请稍候……")

    analyze_button.configure(command=analyze)
    generate_button.configure(command=generate)

    def close() -> None:
        nonlocal closing
        if busy:
            messagebox.showinfo("XJ380 XUP", "当前任务仍在运行，请等待完成。", parent=root)
            return
        closing = True
        root.destroy()

    close_button.configure(command=close)
    try:
        root.protocol("WM_DELETE_WINDOW", close)
        root.mainloop()
    except tk.TclError as error:
        print(f"Tk GUI failed: {error}", file=sys.stderr)
        return 2
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", type=Path)
    parser.add_argument("--target", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--delete", action="append", default=[], help="explicitly emit PATH.dis tombstone")
    parser.add_argument("--min-from", default=DEFAULT_CUMULATIVE_MIN_FROM,
                        help="cumulative package minimum version (default: %(default)s)")
    args = parser.parse_args(argv)
    if args.base is None and args.target is None and args.output is None:
        return run_gui()
    if not args.base or not args.target or not args.output:
        parser.error("--base, --target and --output are required together")
    try:
        result = build_xup(args.base, args.target, args.output, args.delete, args.min_from)
    except (OSError, ValueError) as error:
        print(f"xup_builder: {error}", file=sys.stderr)
        return 1
    print(f"Created {result['output']}")
    print(f"Cumulative base {result['min_from']} -> target {result['target']}")
    print(f"Changed files {len(result['changed'])}, explicit deletions {len(result['deleted'])}")
    if result["delete_candidates"]:
        print("Deletion candidates were left untouched unless --delete was used:")
        for path in result["delete_candidates"]:
            print(f"  {path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
