#!/usr/bin/env python3
from __future__ import annotations

import argparse
import glob
import hashlib
import os
import shutil
import subprocess
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
COMPLETE_BASE_CACHE_VERSION = 2

XBPS_BOOTSTRAP_BASE = (
    "base-minimal bash dash coreutils findutils sed grep gawk diffutils gzip tar "
    "bzip2 util-linux ncurses tzdata which fastfetch gcc binutils make strace "
    "inetutils bind-utils curl"
)


def env(name: str, default: str) -> str:
    value = os.environ.get(name)
    return default if value is None else value


def env_bool(name: str, default: str) -> bool:
    return env(name, default) == "1"


def user_cache_root() -> Path:
    xdg_cache_home = os.environ.get("XDG_CACHE_HOME")
    if xdg_cache_home:
        return Path(xdg_cache_home) / "xj380"
    return Path.home() / ".cache" / "xj380"


def cache_uid_root(prefix: str) -> Path:
    return user_cache_root() / f"{prefix}-{os.getuid()}"


def run(args: list[str], *, cwd: Path = ROOT, env_extra: dict[str, str] | None = None) -> None:
    proc_env = os.environ.copy()
    if env_extra:
        proc_env.update(env_extra)
    subprocess.run(args, cwd=str(cwd), env=proc_env, check=True)


def shell(command: str, *, cwd: Path = ROOT, env_extra: dict[str, str] | None = None) -> None:
    proc_env = os.environ.copy()
    if env_extra:
        proc_env.update(env_extra)
    subprocess.run(["bash", "-lc", command], cwd=str(cwd), env=proc_env, check=True)


def capture(args: list[str]) -> str:
    try:
        return subprocess.check_output(args, cwd=str(ROOT), text=True, stderr=subprocess.DEVNULL).strip()
    except Exception:
        return ""


def chmod_rw(path: Path) -> None:
    shell(f'chmod -R u+rwX "{path}" 2>/dev/null || true')


def reset_dir(path: Path, *, explain_fix: bool = False) -> None:
    chmod_rw(path)
    if path.exists() or path.is_symlink():
        try:
            shutil.rmtree(path)
        except Exception:
            if explain_fix:
                print(f"Cannot remove {path}; fix ownership with:", file=sys.stderr)
                print(f"  sudo chown -R {os.getuid()}:{os.getgid()} {path}", file=sys.stderr)
            raise


def cp(src: str | Path, dst: str | Path) -> None:
    run(["cp", "-a", str(src), str(dst)])


def cp_glob(pattern: str, dst: str | Path) -> None:
    matches = sorted(glob.glob(str(ROOT / pattern)))
    if not matches:
        raise FileNotFoundError(pattern)
    run(["cp", "-a", *matches, str(dst)])


def rm_rf(path: str | Path) -> None:
    run(["rm", "-rf", str(path)])


def mkdir(path: str | Path) -> None:
    Path(path).mkdir(parents=True, exist_ok=True)


def fat_offset_bytes() -> int:
    return 2048 * 512


def complete_base_cache_dir() -> Path:
    return cache_uid_root("complete-base")


def default_vdisk_root() -> Path:
    return cache_uid_root("vdisk") / "XJ380"


def default_installer_root(name: str) -> Path:
    return cache_uid_root("installer") / name


def complete_base_cache_image() -> Path:
    return complete_base_cache_dir() / "XJ380-base.img"


def complete_base_cache_key_file() -> Path:
    return complete_base_cache_dir() / ".cache-key"


def complete_image_base_key_file() -> Path:
    return complete_base_cache_dir() / ".image-base-key"


def complete_runtime_hash_file() -> Path:
    return complete_base_cache_dir() / ".runtime-hashes"


def hash_path(sha: hashlib._hashlib.HASH, path: Path, *, rel_base: Path | None = None) -> None:
    if path.is_file():
        rel = path.relative_to(rel_base) if rel_base is not None else path.relative_to(ROOT)
        sha.update(rel.as_posix().encode())
        sha.update(path.read_bytes())
        return
    if not path.is_dir():
        return
    for item in sorted(path.rglob("*")):
        if item.is_file():
            rel = item.relative_to(rel_base) if rel_base is not None else item.relative_to(ROOT)
            sha.update(rel.as_posix().encode())
            sha.update(item.read_bytes())


def complete_base_cache_key() -> str:
    sha = hashlib.sha256()
    sha.update(f"complete-base-v{COMPLETE_BASE_CACHE_VERSION}".encode())
    sha.update(env("IMAGE_TOOLCHAIN", "clang").encode())
    sha.update(env("HOST_GCC", "gcc").encode())
    sha.update(env("HOST_CLANG", "clang").encode())
    sha.update(env("HOST_CLANGXX", "clang++").encode())
    for rel in (
        "tools/stage_image_base.sh",
        "tools/stage_image_toolchain.sh",
        "tools/stage_elf_deps.sh",
        "tools/stage_image_xbps.sh",
        "tools/stage_prepared_root.sh",
        "tools/stage_xbps_bootstrap.sh",
        "1.c",
    ):
        path = ROOT / rel
        if path.is_file():
            sha.update(rel.encode())
            sha.update(path.read_bytes())
    hash_path(sha, ROOT / "resources/musl")

    for rel in (
        env("APP_BUSYBOX", "resources/apps/busybox"),
        env("APP_FASTFETCH", "resources/apps/fastfetch"),
    ):
        path = Path(rel)
        if not path.is_absolute():
            path = ROOT / path
        if path.exists():
            hash_path(sha, path, rel_base=path.parent if path.is_file() else path)
    return sha.hexdigest()


def file_sha256(path: Path) -> str:
    sha = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            sha.update(chunk)
    return sha.hexdigest()


def payload_hashes(root: Path) -> dict[str, str]:
    hashes: dict[str, str] = {}
    if not root.exists():
        return hashes
    for path in sorted(root.rglob("*")):
        if path.is_file():
            hashes[path.relative_to(root).as_posix()] = file_sha256(path)
    return hashes


def read_hash_manifest(path: Path) -> dict[str, str]:
    hashes: dict[str, str] = {}
    if not path.is_file():
        return hashes
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        digest, _, rel = line.partition("\t")
        if digest and rel:
            hashes[rel] = digest
    return hashes


def write_hash_manifest(path: Path, hashes: dict[str, str]) -> None:
    mkdir(path.parent)
    text = "".join(f"{digest}\t{rel}\n" for rel, digest in sorted(hashes.items()))
    path.write_text(text, encoding="utf-8")


def stage_base(root: Path) -> None:
    run(["sh", "tools/stage_image_base.sh", str(root)])


def host_gcc_triple() -> str:
    return capture([env("HOST_GCC", "gcc"), "-dumpmachine"])


def stage_selfhost_user(root: Path) -> None:
    for rel in ("apps/user", "apps/include", "apps/lib", "apps/third_party", "apps/liballoc-x86_64.a"):
        rm_rf(root / rel)
    mkdir(root / "apps/third_party")
    cp(ROOT / "user", root / "apps/user")
    cp(ROOT / "include", root / "apps/include")
    cp(ROOT / "lib", root / "apps/lib")
    cp(ROOT / "liballoc-x86_64.a", root / "apps/liballoc-x86_64.a")
    for rel in ("third_party/mbedtls-src", "third_party/litehtml", "third_party/libvterm"):
        cp(ROOT / rel, root / "apps/third_party")
    shell(f'find "{root / "apps/user"}" "{root / "apps/third_party"}" -type d -name .git -prune -exec rm -rf {{}} +')


def stage_linux_compat(root: Path) -> None:
    stage_selfhost_user(root)
    triple = host_gcc_triple()
    rm_rf(root / "lib/libc.so")
    mkdir(root / "lib")
    mkdir(root / "usr/lib")
    mkdir(root / "lib64")
    if Path("/usr/lib/ld-linux-x86-64.so.2").exists():
        cp("/usr/lib/ld-linux-x86-64.so.2", root / "usr/lib/ld-linux-x86-64.so.2")
        cp("/usr/lib/ld-linux-x86-64.so.2", root / "lib64/ld-linux-x86-64.so.2")
    elif Path("/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2").exists():
        cp("/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2", root / "lib64/ld-linux-x86-64.so.2")
    cp(ROOT / "resources/musl/ld-musl-x86_64.so.1", root / "lib/ld-musl-x86_64.so.1")
    cp(ROOT / "resources/musl/libc.musl-x86_64.so.1", root / "lib/libc.musl-x86_64.so.1")
    cp("/usr/lib/libgcc_s.so.1", root / "lib/libgcc_s.so.1")
    if Path("/usr/lib/libc.so").exists():
        cp("/usr/lib/libc.so", root / "usr/lib/libc.so")
    if Path("/usr/lib/libc.so.6").exists():
        cp("/usr/lib/libc.so.6", root / "usr/lib/libc.so.6")
        cp("/usr/lib/libc.so.6", root / "lib64/libc.so.6")
    if Path("/usr/lib/libc_nonshared.a").exists():
        cp("/usr/lib/libc_nonshared.a", root / "usr/lib/libc_nonshared.a")
    if triple:
        cp(f"/lib/{triple}/libc.so.6", root / "lib64/libc.so.6")

    if env_bool("IMAGE_BUSYBOX", "1"):
        cp(env("APP_BUSYBOX", "resources/apps/busybox"), root / "apps/busybox")
    if (ROOT / "lolcat_100.0.1-3_all.deb").exists():
        cp(ROOT / "lolcat_100.0.1-3_all.deb", root / "apps/lolcat.deb")
    cp(env("APP_FASTFETCH", "resources/apps/fastfetch"), root / "apps/fastfetch")
    cp(ROOT / "1.c", root / "apps/1.c")

    stage_env = {
        "IMAGE_TOOLCHAIN": env("IMAGE_TOOLCHAIN", "clang"),
        "HOST_GCC": env("HOST_GCC", "gcc"),
        "HOST_CLANG": env("HOST_CLANG", "clang"),
        "HOST_CLANGXX": env("HOST_CLANGXX", "clang++"),
        "HOST_LLVM_AR": env("HOST_LLVM_AR", "llvm-ar"),
        "HOST_LLVM_RANLIB": env("HOST_LLVM_RANLIB", "llvm-ranlib"),
        "STAGE_ELF_DEPS": env("STAGE_ELF_DEPS", "tools/stage_elf_deps.sh"),
    }
    run(["sh", env("STAGE_IMAGE_TOOLCHAIN", "tools/stage_image_toolchain.sh"), str(root)], env_extra=stage_env)
    run([env("STAGE_ELF_DEPS", "tools/stage_elf_deps.sh"), str(root), env("APP_FASTFETCH", "resources/apps/fastfetch")])

    package_manager = env("IMAGE_PACKAGE_MANAGER", "xbps")
    if package_manager == "xbps":
        run(
            ["sh", env("STAGE_IMAGE_XBPS", "tools/stage_image_xbps.sh"), str(root)],
            env_extra={
                "IMAGE_BUSYBOX": env("IMAGE_BUSYBOX", "1"),
                "APP_BUSYBOX": env("APP_BUSYBOX", "resources/apps/busybox"),
                "STAGE_ELF_DEPS": env("STAGE_ELF_DEPS", "tools/stage_elf_deps.sh"),
            },
        )
        if env("XBPS_BOOTSTRAP", XBPS_BOOTSTRAP_BASE):
            prepared = Path(env("XBPS_PREPARE_ROOT", "Bf/xbps-root"))
            if not (prepared / "var/db/xbps").is_dir():
                print(f"missing prepared xbps root: {prepared}", file=sys.stderr)
                print("run: ninja prepare", file=sys.stderr)
                raise SystemExit(1)
            run(
                ["sh", env("STAGE_PREPARED_ROOT", "tools/stage_prepared_root.sh"), str(prepared), str(root)],
                env_extra={"IMAGE_BUSYBOX": env("IMAGE_BUSYBOX", "1")},
            )
    elif package_manager != "none":
        print(f"unsupported IMAGE_PACKAGE_MANAGER={package_manager} (expected xbps or none)", file=sys.stderr)
        raise SystemExit(1)


def copy_system_apps(root: Path) -> None:
    system = root / "apps/system"
    builtin = root / "apps/builtin"
    apps = root / "apps"
    for name in ("shell", "login", "dock", "desktop", "fmanager", "taskmgr", "ctrlmenu", "xjver", "elfrun", "launcher", "filedlg"):
        cp(ROOT / f"out/{name}.elf", system)
    for name in ("calc", "texter", "picturer", "browser", "nut"):
        cp(ROOT / f"out/{name}.elf", builtin)
    for name in ("init", "session-main", "busyterm", "bcms-sp", "sigtest", "posixdemo", "libctest", "msgtest"):
        cp(ROOT / f"out/{name}.elf", apps)
    cp(ROOT / "out/dyn-hello", apps)
    for name in ("gsmand", "gsmanctl", "gslogd", "gslogctl"):
        cp(ROOT / f"out/{name}", apps)


def copy_common_assets(root: Path) -> None:
    cp(ROOT / "font/ttf/XJ380F.ttf", root / "system/font")
    cp(ROOT / "font/ttf/XJ380C.ttf", root / "system/font")
    cp_glob("graphics/window/theme/skyglass/*.*", root / "system/theme/skyglass")
    cp(ROOT / "graphics/peek.png", root / "system/foxland")
    cp_glob("graphics/logo/*.*", root / "system")
    cp_glob("graphics/icon/*.*", root / "system/icon")


def copy_modules(root: Path) -> None:
    builtin_xhci = env_bool("BUILTIN_XHCI", "1")
    for sys_file in sorted((ROOT / "out").glob("*.sys")):
        if builtin_xhci and sys_file.name == "xhci.sys":
            continue
        cp(sys_file, root / "mod")


def copy_stardust_examples(root: Path) -> None:
    cp(ROOT / "out/helloworld.elf", root / "apps/builtin")
    cp(ROOT / "out/layout.elf", root / "apps/builtin")
    if (ROOT / "frameworks/StardustUI/examples/duckchat").is_dir() and (ROOT / "out/duckchat.elf").is_file():
        cp(ROOT / "out/duckchat.elf", root / "apps/builtin")


def fix_links(root: Path) -> None:
    shell(f'find "{root}" -xtype l -delete')
    shell(
        "find "
        + str(root)
        + r""" -type l -exec sh -c 'for lnk do tmp=${lnk}.xj380-copy; cp -aL "$lnk" "$tmp" 2>/dev/null && rm -f "$lnk" && mv "$tmp" "$lnk" || { rm -rf "$tmp"; rm -f "$lnk"; }; done' sh {} +"""
    )


def stage_runtime_payload(root: Path) -> None:
    cp(ROOT / "user/fmanager/fm_bg.png", root / "system/resources/image")
    cp(ROOT / "out/BOOTX64.efi", root / "EFI/BOOT")
    cp(ROOT / "out/kernel.krl", root / "system")
    copy_system_apps(root)
    copy_common_assets(root)
    copy_modules(root)
    cp_glob("resources/*", root / "system/resources")
    copy_stardust_examples(root)
    if (ROOT / "resources/gsman/services").is_dir():
        cp(ROOT / "resources/gsman/services", root / "etc/gsman")


def strip_linux_compat_payload(root: Path) -> None:
    for rel in (
        "apps/1.c",
        "apps/busybox",
        "apps/fastfetch",
        "apps/include",
        "apps/lib",
        "apps/liballoc-x86_64.a",
        "apps/lolcat.deb",
        "apps/third_party",
        "apps/user",
        "lib",
        "lib64",
        "usr/bin",
        "usr/include",
        "usr/lib",
        "usr/libexec",
        "usr/local",
        "usr/sbin",
    ):
        rm_rf(root / rel)


def stage_full_system(root: Path, *, include_linux_compat: bool) -> None:
    stage_base(root)
    stage_runtime_payload(root)
    if include_linux_compat:
        stage_linux_compat(root)
    fix_links(root)


def stage_incremental_payload(root: Path) -> None:
    reset_dir(root)
    stage_base(root)
    stage_runtime_payload(root)
    fix_links(root)


def prune_unchanged_payload(root: Path, old_hashes: dict[str, str], new_hashes: dict[str, str]) -> int:
    removed = 0
    for rel, digest in new_hashes.items():
        if old_hashes.get(rel) != digest:
            continue
        path = root / rel
        if path.is_file():
            path.unlink()
            removed += 1
    for path in sorted((p for p in root.rglob("*") if p.is_dir()), reverse=True):
        try:
            path.rmdir()
        except OSError:
            pass
    return removed


def payload_has_files(root: Path) -> bool:
    return root.exists() and any(path.is_file() for path in root.rglob("*"))


def write_root_to_image(image: Path, root: Path) -> None:
    if not payload_has_files(root):
        print("No changed files to copy into image.")
        return
    proc = subprocess.run(
        ["bash", "-lc", f'mcopy -o -s -i "{image}"@@{fat_offset_bytes()} "{root}"/* ::'],
        cwd=str(ROOT),
        env=os.environ.copy(),
        check=False,
    )
    if proc.returncode == 0:
        return
    for fat_path in ("::/EFI/BOOT/BOOTX64.efi", "::/system/kernel.krl", "::/apps/system/shell.elf", "::/mod/e1000.sys"):
        verify = subprocess.run(
            ["mdir", "-i", f"{image}@@{fat_offset_bytes()}", fat_path],
            cwd=str(ROOT),
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
        if verify.returncode != 0:
            raise subprocess.CalledProcessError(proc.returncode, proc.args)


def can_incremental_complete(image: Path) -> bool:
    if not env_bool("COMPLETE_INCREMENTAL", "1"):
        return False
    if not image.is_file():
        return False
    try:
        proc = subprocess.run(
            ["mdir", "-i", f"{image}@@{fat_offset_bytes()}", "::/usr/lib/libc.so"],
            cwd=str(ROOT),
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
    except FileNotFoundError:
        return False
    return proc.returncode == 0


def build_disk_image(image: Path, root: Path, *, include_linux_compat: bool) -> None:
    image.unlink(missing_ok=True)
    reset_dir(root, explain_fix=True)
    run(["dd", "if=/dev/zero", f"of={image}", "bs=1M", f"count={env('VDISK_SIZE_MIB', '3072')}"])
    sudo = env("VDISK_SUDO", "").strip()
    shell(f'{sudo + " " if sudo else ""}sgdisk "{image}" -n 1:2048 -t 1:ef00')
    shell(
        f'{sudo + " " if sudo else ""}mkfs.vfat -F 32 --offset 2048 -S 512 '
        f'"{image}" $(( {env("VDISK_FAT_MIB", "3072")} * 1024 ))'
    )
    stage_full_system(root, include_linux_compat=include_linux_compat)
    write_root_to_image(image, root)
    reset_dir(root, explain_fix=True)


def ensure_complete_base_image() -> Path:
    cache_dir = complete_base_cache_dir()
    cache_image = complete_base_cache_image()
    cache_key_file = complete_base_cache_key_file()
    cache_key = complete_base_cache_key()
    if (
        env_bool("COMPLETE_BASE_REFRESH", "0")
        or not cache_image.is_file()
        or not cache_key_file.is_file()
        or cache_key_file.read_text(encoding="utf-8").strip() != cache_key
    ):
        print(f"Rebuilding complete base image cache: {cache_image}")
        mkdir(cache_dir)
        root = cache_dir / "root"
        build_disk_image(cache_image, root, include_linux_compat=True)
        cache_key_file.write_text(cache_key + "\n", encoding="utf-8")
    return cache_image


def prepare() -> None:
    if env("IMAGE_PACKAGE_MANAGER", "xbps") == "xbps" and env("XBPS_BOOTSTRAP", XBPS_BOOTSTRAP_BASE):
        root = Path(env("XBPS_PREPARE_ROOT", "Bf/xbps-root"))
        marker = root / ".xj380-bootstrap-complete"
        chmod_rw(root)
        rm_rf(root)
        run(
            ["sh", env("STAGE_XBPS_BOOTSTRAP", "tools/stage_xbps_bootstrap.sh"), str(root)],
            env_extra={
                "IMAGE_BUSYBOX": env("IMAGE_BUSYBOX", "1"),
                "XBPS_BOOTSTRAP": env("XBPS_BOOTSTRAP", XBPS_BOOTSTRAP_BASE),
                "XBPS_BOOTSTRAP_BASE": env("XBPS_BOOTSTRAP_BASE", XBPS_BOOTSTRAP_BASE),
                "BF_DIR": env("BF_DIR", "Bf"),
            },
        )
        marker.touch()
    else:
        print(f"Nothing to prepare for IMAGE_PACKAGE_MANAGER={env('IMAGE_PACKAGE_MANAGER', 'xbps')}")


def installer_prepare() -> None:
    if env("IMAGE_PACKAGE_MANAGER", "xbps") != "xbps" or not env("XBPS_BOOTSTRAP", XBPS_BOOTSTRAP_BASE):
        return
    root = Path(env("XBPS_PREPARE_ROOT", "Bf/xbps-root"))
    marker = root / ".xj380-bootstrap-complete"
    if marker.is_file() or (root / "usr/bin/gcc").is_file():
        return
    print(f"Preparing installer xbps root: {root}")
    prepare()


def vdisk(*, complete: bool) -> None:
    image = ROOT / "XJ380.img"
    vdisk_root = Path(env("VDISK_ROOT", str(default_vdisk_root())))
    if complete:
        base_image = ensure_complete_base_image()
        cache_key = complete_base_cache_key()
        image_key_file = complete_image_base_key_file()
        manifest_file = complete_runtime_hash_file()
        old_hashes = read_hash_manifest(manifest_file)
        stage_incremental_payload(vdisk_root)
        new_hashes = payload_hashes(vdisk_root)
        removed_files = sorted(set(old_hashes) - set(new_hashes))
        refresh_image = (
            env_bool("COMPLETE_IMAGE_REFRESH", "0")
            or not image.is_file()
            or not manifest_file.is_file()
            or not image_key_file.is_file()
            or image_key_file.read_text(encoding="utf-8").strip() != cache_key
            or bool(removed_files)
        )
        if refresh_image:
            print(f"Refreshing complete image from cache: {base_image}")
            if removed_files:
                print(f"Detected removed payload files: {len(removed_files)}")
            run(["cp", "--reflink=auto", str(base_image), str(image)])
        else:
            print(f"Incrementally updating changed files in complete image: {image}")
        removed = prune_unchanged_payload(vdisk_root, old_hashes, new_hashes)
        if removed:
            print(f"Skipped unchanged files: {removed}")
        write_root_to_image(image, vdisk_root)
        write_hash_manifest(manifest_file, new_hashes)
        image_key_file.write_text(cache_key + "\n", encoding="utf-8")
        reset_dir(vdisk_root, explain_fix=True)
        return

    build_disk_image(image, vdisk_root, include_linux_compat=False)


def installer_system_stage() -> None:
    installer_prepare()
    root = Path(env("INSTALLER_SYSTEM_ROOT", str(default_installer_root("system-root"))))
    reset_dir(root)
    stage_full_system(root, include_linux_compat=True)
    run(["python3", env("MAKE_PAK", "tools/make_pak.py"), str(root), env("INSTALLER_SYSTEM_PAK", "out/system-payload.pak")])


def installer_root_stage() -> None:
    root = Path(env("INSTALLER_ROOT", str(default_installer_root("installer-root"))))
    reset_dir(root)
    for rel in (
        "apps",
        "apps/system",
        "apps/builtin",
        "system/font",
        "system/theme/skyglass",
        "system/icon",
        "system/resources/image",
        "tmp",
    ):
        mkdir(root / rel)
    cp(ROOT / "out/installer.elf", root / "apps/installer.elf")
    cp(ROOT / "out/shell.elf", root / "apps/system/shell.elf")
    cp(ROOT / "out/filedlg.elf", root / "apps/system/filedlg.elf")
    copy_common_assets(root)
    cp(ROOT / "resources/svg", root / "system/resources/svg")
    run(["python3", env("MAKE_PAK", "tools/make_pak.py"), str(root), env("INSTALLER_ROOT_PAK", "out/installer-root.pak")])


def installer_iso() -> None:
    (ROOT / "XJ380-installer.iso").unlink(missing_ok=True)
    run(
        [
            "sh",
            env("MAKE_INSTALLER_ISO", "tools/make_installer_iso.sh"),
            env("INSTALLER_ISO_ROOT", str(default_installer_root("iso-root"))),
            "out/BOOTX64.efi",
            "out/kernel.krl",
            env("INSTALLER_ROOT_PAK", "out/installer-root.pak"),
            env("INSTALLER_SYSTEM_PAK", "out/system-payload.pak"),
        ]
    )


def vmdk() -> None:
    (ROOT / "XJ380.vmdk").unlink(missing_ok=True)
    run(["qemu-img", "convert", "-O", "vmdk", "XJ380.img", "XJ380.vmdk"])


def qemu_cmd() -> str:
    debug_flag = "-s -S" if env_bool("DEBUG", "1") else ""
    sudo_cmd = ""
    if env_bool("SUDO", "1"):
        sudo_cmd = f"sudo -E env DISPLAY={os.environ.get('DISPLAY', '')} XAUTHORITY={os.environ.get('XAUTHORITY', '')} "
    kvm_flag = "--enable-kvm -cpu host" if env_bool("KVM", "1") else "-cpu max"
    if env_bool("USB_BOOT", "0"):
        storage = (
            "-drive if=none,id=usbdisk,file=XJ380.img,index=0,format=raw "
            "-device usb-storage,bus=xhci.0,port=3,drive=usbdisk,bootindex=0"
        )
    else:
        storage = (
            "-drive if=none,id=harddisk,file=XJ380.img,index=0,format=raw "
            "-device ahci,id=ahci -device ide-hd,bus=ahci.0,drive=harddisk,bootindex=0"
        )
    return (
        f"{sudo_cmd}qemu-system-x86_64 --display {env('DISPLAY_BACKEND', 'gtk')} -M q35 -bios OVMF.fd "
        f"-m 8192 -smp {env('SMP', '4')} {kvm_flag} -device qemu-xhci,id=xhci {storage} "
        "-boot strict=on "
        f"{env('USB_XHCI_DEVICES', '-device usb-kbd,bus=xhci.0,port=1 -device usb-mouse,bus=xhci.0,port=2')} "
        f"-serial file:serial.log -audiodev {env('AUDIO_BACKEND', 'sdl')},id=snd0 "
        f"-device ich9-intel-hda -device {env('HDA_CODEC', 'hda-output')},audiodev=snd0 "
        "-netdev user,id=net0,hostfwd=tcp::2323-:2323 -device e1000,netdev=net0 "
        f"{debug_flag} -monitor stdio"
    )


def run_qemu() -> None:
    (ROOT / "serial.log").unlink(missing_ok=True)
    shell(qemu_cmd())


def clean() -> None:
    for rel in ("out", "XJ380.img", "serial.log", "kernel/build_config.h"):
        rm_rf(ROOT / rel)
    print("Removed build files.")


def root_sources() -> tuple[list[Path], list[Path], list[Path]]:
    roots = [ROOT / p for p in ("kernel", "driver", "graphics", "font", "lib")]
    c_files: list[Path] = []
    cpp_files: list[Path] = []
    h_files = list((ROOT / "include").rglob("*.h")) + list((ROOT / "include").rglob("*.hpp"))
    for base in roots:
        c_files.extend(base.rglob("*.c"))
        cpp_files.extend(base.rglob("*.cpp"))
    return sorted(c_files), sorted(cpp_files), sorted(h_files)


def format_sources() -> None:
    c_files, cpp_files, h_files = root_sources()
    for path in c_files + cpp_files + h_files:
        print(f"Formatting {path.relative_to(ROOT)}")
        run(["clang-format", "-i", str(path)])
    print("Formatted all the code ...")


def check_sources() -> None:
    c_files, cpp_files, h_files = root_sources()
    c_flags = (
        "-O0 -g -mno-red-zone -mstackrealign -nostdlib -ffreestanding -fno-builtin "
        "-m64 -fno-stack-protector -fno-exceptions -std=c11 -fshort-wchar -nostdinc "
        "-mno-80387 -I./include"
    ).split()
    cpp_flags = (
        "-O0 -g -mno-red-zone -mstackrealign -nostdlib -ffreestanding -fno-builtin "
        "-m64 -fno-stack-protector -fno-exceptions -fno-rtti -std=gnu++17 -fshort-wchar "
        "-nostdinc -fno-use-cxa-atexit -fno-threadsafe-statics -mno-80387 "
        "-Wno-int-to-pointer-cast -Wno-macro-redefined -Wno-c11-extensions "
        "-Wno-c99-extensions -Wno-gnu-statement-expression-from-macro-expansion "
        "-I./include -Wno-writable-strings -Wno-c++11-narrowing"
    ).split()
    for path in c_files:
        print(f"Checking C {path.relative_to(ROOT)}")
        run(["clang-tidy", str(path), "--", *c_flags])
    for path in h_files:
        print(f"Checking Header {path.relative_to(ROOT)}")
        run(["clang-tidy", str(path), "--", *c_flags])
    for path in cpp_files:
        print(f"Checking CPP {path.relative_to(ROOT)}")
        run(["clang-tidy", str(path), "--", *cpp_flags])
    print("Checked all the code ...")


def gen_clangd() -> None:
    templates = sorted(ROOT.rglob(".clangd_template"))
    for template in templates:
        out = template.with_name(".clangd")
        out.unlink(missing_ok=True)
    workspace = str(ROOT)
    for template in templates:
        out = template.with_name(".clangd")
        text = template.read_text(encoding="utf-8").replace("${workspaceFolder}", workspace)
        out.write_text("# Generated by Ninja build\n" + text, encoding="utf-8")
        print(f"\033[1;32m[Done]\033[0m {out.relative_to(ROOT)} was generated.")
    print("\033[1;32m[Done]\033[0m .clangd configurations was generated.\n")


def human_size(size: int) -> str:
    value = float(size)
    for unit in ("B", "KB", "MB", "GB", "TB"):
        if value < 1024.0 or unit == "TB":
            return f"{value:.1f} {unit}" if unit != "B" else f"{int(value)} B"
        value /= 1024.0
    return f"{size} B"


def print_size_group(title: str, files: list[Path]) -> None:
    print(f"\n{title}")
    print("-" * 64)
    any_file = False
    for path in files:
        full = ROOT / path
        if not full.is_file():
            print(f"{path.as_posix():42} 未生成")
            continue
        any_file = True
        print(f"{path.as_posix():42} {human_size(full.stat().st_size):>12}")
    if not any_file:
        print("没有已生成的文件。")


def size_report() -> None:
    print("XJ380 构建产物大小")
    print("=" * 64)
    print_size_group("核心", [Path("out/kernel.krl"), Path("out/BOOTX64.efi")])
    print_size_group(
        "主要应用",
        [
            Path("out/shell.elf"),
            Path("out/fmanager.elf"),
            Path("out/ctrlmenu.elf"),
            Path("out/xjver.elf"),
            Path("out/elfrun.elf"),
            Path("out/launcher.elf"),
            Path("out/taskmgr.elf"),
            Path("out/filedlg.elf"),
            Path("out/installer.elf"),
            Path("out/calc.elf"),
            Path("out/texter.elf"),
            Path("out/picturer.elf"),
            Path("out/browser.elf"),
            Path("out/httpget.elf"),
            Path("out/nut.elf"),
            Path("out/busyterm.elf"),
            Path("out/bcms-sp.elf"),
        ],
    )
    print_size_group("内核模块", [Path("out/e1000.sys"), Path("out/netserver.sys"), Path("out/xhci.sys")])
    print_size_group(
        "StardustUI 示例",
        [Path("out/helloworld.elf"), Path("out/layout.elf"), Path("out/duckchat.elf")],
    )
    print_size_group(
        "镜像 / 安装介质",
        [
            Path("XJ380.img"),
            Path("XJ380.vmdk"),
            Path("XJ380-installer.iso"),
            Path("out/system-payload.pak"),
            Path("out/installer-root.pak"),
        ],
    )


def find_tool(names: list[str]) -> str | None:
    extra_paths = [
        Path("/usr/sbin"),
        Path("/sbin"),
        Path("/usr/local/sbin"),
        Path.home() / ".cargo/bin",
        Path("/snap/bin"),
        Path("/home/leon/.rustup/toolchains/stable-x86_64-unknown-linux-gnu/bin"),
    ]
    for name in names:
        found = shutil.which(name)
        if found:
            return found
        for base in extra_paths:
            candidate = base / name
            if candidate.exists() and os.access(candidate, os.X_OK):
                return str(candidate)
    return None


def env_tool(name: str, default: str) -> str:
    value = env(name, default).strip()
    if not value:
        return default
    return value.split()[0]


def check_required_tool(
    missing: list[tuple[str, str, str]],
    display: str,
    aliases: list[str],
    purpose: str,
    hint: str,
) -> str | None:
    found = find_tool(aliases)
    if found:
        print(f"[OK]   {display:28} {found}")
        return found

    print(f"[缺失] {display:28} {purpose}")
    missing.append((display, purpose, hint))
    return None


def find_browser_builtins(clang: str | None = None) -> tuple[str | None, str]:
    override = os.environ.get("BROWSER_BUILTINS")
    if override:
        if Path(override).is_file():
            return override, "BROWSER_BUILTINS"
        return None, f"BROWSER_BUILTINS points to a missing file: {override}"

    clang_bin = clang or find_tool(["clang"])
    if clang_bin:
        runtime_dir = capture([clang_bin, "--print-runtime-dir"])
        candidate = Path(runtime_dir) / "libclang_rt.builtins-x86_64.a" if runtime_dir else Path()
        if candidate.is_file():
            return str(candidate), "clang runtime dir"

    matches = sorted(Path("/usr/lib/clang").glob("**/libclang_rt.builtins-x86_64.a"))
    if matches:
        return str(matches[-1]), "/usr/lib/clang"

    return None, "libclang_rt.builtins-x86_64.a not found"


def check_tools() -> None:
    missing: list[tuple[str, str, str]] = []
    prefix = env("COMPILER_PREFIX", "")
    print("XJ380 Ninja 构建工具检查")
    print("=" * 64)

    clang = check_required_tool(missing, "clang", [env_tool("CC", prefix + "clang"), "clang"],
                                "编译内核 C/ASM 和部分模块", "sudo apt install clang")
    check_required_tool(missing, "clang++", [env_tool("CPP", prefix + "clang++"), "clang++"],
                        "编译内核 C++ 和模块", "sudo apt install clang")
    check_required_tool(missing, "g++", [env_tool("CXX", "g++"), "g++"], "编译用户态 C++ 和浏览器 hosted 对象",
                        "sudo apt install g++")
    check_required_tool(missing, "ld", [env_tool("LD", prefix + "ld"), "ld"], "链接内核和用户态 ELF",
                        "sudo apt install binutils")
    check_required_tool(missing, "ld.lld", ["ld.lld", "lld"], "提供 LLVM lld 链接器，避免 CI/本地缺 lld 后分散失败",
                        "sudo apt install lld")
    check_required_tool(missing, "objcopy", [env_tool("OBJC", prefix + "objcopy"), "objcopy"],
                        "打包内置二进制资源", "sudo apt install binutils")
    check_required_tool(missing, "nasm", [env_tool("NASM", prefix + "nasm"), "nasm"], "编译 NASM 汇编",
                        "sudo apt install nasm")
    rustc = check_required_tool(missing, "rustc", [env_tool("RUSTC", "rustc"), "rustc"],
                                "编译 Rust no_std 用户态应用", "rustup toolchain install stable")
    check_required_tool(missing, "x86_64-w64-mingw32-gcc", ["x86_64-w64-mingw32-gcc"], "编译 UEFI bootloader",
                        "sudo apt install gcc-mingw-w64-x86-64")
    check_required_tool(missing, "python3", ["python3"], "生成 Ninja 和打包 installer payload",
                        "sudo apt install python3")
    check_required_tool(missing, "ninja", ["ninja", "ninja-build"], "执行 Ninja 构建",
                        "sudo apt install ninja-build")
    check_required_tool(missing, "mcopy", ["mcopy"], "写入 FAT 磁盘镜像", "sudo apt install mtools")
    check_required_tool(missing, "sgdisk", ["sgdisk"], "创建 GPT/EFI 分区", "sudo apt install gdisk")
    check_required_tool(missing, "mkfs.vfat", ["mkfs.vfat"], "格式化 FAT32 EFI 分区",
                        "sudo apt install dosfstools")
    check_required_tool(missing, "qemu-system-x86_64", ["qemu-system-x86_64"], "运行 XJ380 / installer",
                        "sudo apt install qemu-system-x86")
    check_required_tool(missing, "qemu-img", ["qemu-img"], "生成 VMDK 镜像", "sudo apt install qemu-utils")
    check_required_tool(missing, "xorriso", ["xorriso"], "生成 UEFI 安装 ISO", "sudo apt install xorriso")

    if rustc:
        rust_target = env("RUST_TARGET", "x86_64-unknown-none")
        libdir = capture([rustc, "--print", "target-libdir", "--target", rust_target])
        rust_libs_ok = False
        if libdir:
            rust_libs_ok = bool(list(Path(libdir).glob("libcore-*.rlib"))) and bool(
                list(Path(libdir).glob("libcompiler_builtins-*.rlib"))
            )
        if rust_libs_ok:
            print(f"[OK]   rust target {rust_target:14} {libdir}")
        else:
            print(f"[缺失] rust target {rust_target:14} 编译 Rust no_std 用户态应用需要该目标")
            missing.append((f"rust target {rust_target}", "缺少 libcore/libcompiler_builtins",
                            f"rustup target add {rust_target}"))

    builtins, builtins_source = find_browser_builtins(clang)
    if builtins:
        print(f"[OK]   libclang_rt.builtins       {builtins} ({builtins_source})")
    else:
        print(f"[缺失] libclang_rt.builtins       浏览器/httpget/nut 链接需要 compiler-rt builtins")
        missing.append(("libclang_rt.builtins-x86_64.a", builtins_source,
                        "sudo apt install clang；或设置 BROWSER_BUILTINS=/path/to/libclang_rt.builtins-x86_64.a"))

    if missing:
        print("\n缺失工具和建议安装命令：")
        for display, purpose, hint in missing:
            print(f"- {display}: {purpose}；建议：{hint}")
        raise SystemExit(1)

    print("\n所有关键工具都已找到。")


def graph() -> None:
    ninja = find_tool(["ninja", "ninja-build"])
    if not ninja:
        print("缺少 ninja，无法输出构建图。建议：sudo apt install ninja-build", file=sys.stderr)
        raise SystemExit(1)

    out_dir = ROOT / "out"
    out_dir.mkdir(parents=True, exist_ok=True)
    dot_path = out_dir / "build-graph.dot"
    targets = env("NINJA_GRAPH_TARGETS", "all vdisk installer.iso").split()
    with dot_path.open("w", encoding="utf-8") as f:
        subprocess.run([ninja, "-t", "graph", *targets], cwd=str(ROOT), stdout=f, check=True)

    print(f"已输出 Ninja 构建图: {dot_path.relative_to(ROOT)}")
    dot = find_tool(["dot"])
    if dot:
        svg_path = out_dir / "build-graph.svg"
        subprocess.run([dot, "-Tsvg", str(dot_path), "-o", str(svg_path)], cwd=str(ROOT), check=True)
        print(f"已输出 SVG 构建图: {svg_path.relative_to(ROOT)}")
    else:
        print("未找到 graphviz dot，跳过 SVG。需要 SVG 可安装：sudo apt install graphviz")


def browser_builtins() -> None:
    builtins, reason = find_browser_builtins()
    if builtins:
        print(builtins)
        return

    print(f"Cannot find libclang_rt.builtins-x86_64.a: {reason}", file=sys.stderr)
    raise SystemExit(1)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("command")
    args = parser.parse_args()

    commands = {
        "prepare": prepare,
        "installer-prepare": installer_prepare,
        "stage-selfhost-user": lambda: stage_selfhost_user(Path(env("VDISK_ROOT", str(default_vdisk_root())))),
        "stage-linux-compat": lambda: stage_linux_compat(Path(env("VDISK_ROOT", str(default_vdisk_root())))),
        "vdisk": lambda: vdisk(complete=False),
        "complete": lambda: vdisk(complete=True),
        "installer-system-stage": installer_system_stage,
        "installer-root-stage": installer_root_stage,
        "installer-iso": installer_iso,
        "vmdk": vmdk,
        "run": run_qemu,
        "clean": clean,
        "format": format_sources,
        "check": check_sources,
        "gen-clangd": gen_clangd,
        "size": size_report,
        "check-tools": check_tools,
        "graph": graph,
        "browser-builtins": browser_builtins,
    }
    try:
        commands[args.command]()
    except KeyError:
        parser.error(f"unknown command: {args.command}")


if __name__ == "__main__":
    main()
