"""Compile XArchive's pinned C codec subset for the freestanding user process."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import subprocess
import sys
import shutil
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "third_party/xarchive"
PORT = ROOT / "user/xarchive/port"
MBED = ROOT / "third_party/mbedtls-src"
PATCHED = ("archive_read_support_filter_gzip.c", "archive_read_support_format_7zip.c",
           "archive_write_set_format_7zip.c", "archive_read_support_format_rar5.c")
CRYPTO = ["aes", "md", "sha1", "sha256", "pkcs5", "platform_util"]


def sources():
    return [PORT / "rar_stream.c"] + sorted(SRC.rglob("*.c")) + [MBED / f"library/{name}.c" for name in CRYPTO]


def build(output, cc, host=False):
    flags = ["-std=gnu11", "-Os", "-m64", "-mno-red-zone", "-ffreestanding", "-fno-builtin",
             "-fno-stack-protector", "-fno-strict-aliasing", "-fno-pie", "-fno-pic",
             "-ffunction-sections", "-fdata-sections", "-DNDEBUG",
             "-DHAVE_CONFIG_H", "-DBZ_NO_STDIO", "-DZSTD_DISABLE_ASM=1", "-DZSTD_LEGACY_SUPPORT=0",
             "-DZSTD_DISABLE_INTRINSICS", "-DZSTD_TRACE=0", '-DMBEDTLS_CONFIG_FILE="crypto.h"']
    xz = SRC / "xz"
    for directory in [PORT, MBED / "include", SRC / "zlib", SRC / "bzip2", SRC / "zstd",
                      *[xz / part for part in ("api", "port", "common", "check", "lz", "lzma",
                                               "delta", "rangecoder", "simple")]]:
        flags.extend(["-I", str(directory)])
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="xa-codecs-") as tmp:
        # Keep the vendored release untouched. Apply the small format hooks
        # to private build copies and fail if the pinned context changes.
        for name in PATCHED:
            shutil.copyfile(SRC / "archive" / name, Path(tmp) / name)
        for patch in ("seven.patch", "rar.patch", "gzip.patch"):
            subprocess.run(["patch", "--silent", "--batch", "--fuzz=0", "-p0", "-i", PORT / patch],
                           cwd=tmp, check=True)

        def compile_file(path):
            obj = Path(tmp) / (path.parent.name + "_" + path.stem + ".o")
            extra = []
            if path.name in PATCHED:
                path = Path(tmp) / path.name
                extra = ["-I", str(SRC / "archive")]
            if path.name == "archive_util.c":
                extra.append("-D__archive_mktemp=xa_unused_mktemp")
            subprocess.run([cc, *flags, *extra, "-c", path, "-o", obj], check=True)
            return obj
        with ThreadPoolExecutor(max_workers=min(6, os.cpu_count() or 1)) as pool:
            objects = list(pool.map(compile_file, sources() + ([] if host else [PORT / "runtime.c"])))
        subprocess.run(["ar", "rcs", Path(tmp) / "codecs.a", *objects], check=True)
        shutil.copyfile(Path(tmp) / "codecs.a", output)


if __name__ == "__main__":
    build(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else "clang", "--host" in sys.argv)
