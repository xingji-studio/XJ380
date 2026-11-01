"""Build the real hosted litehtml/Gumbo engine for browser regression harnesses."""

from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import os
import subprocess


ROOT = Path(__file__).resolve().parents[1]
ENGINE = ROOT / "third_party/litehtml"


def include_flags():
    return ["-I" + str(path) for path in (
        ROOT / "user/browser", ENGINE / "include", ENGINE / "include/litehtml",
        ENGINE / "src", ENGINE / "src/gumbo", ENGINE / "src/gumbo/include",
        ENGINE / "src/gumbo/include/gumbo",
    )]


def sanitizer_flags(sanitize=True):
    return ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"] if sanitize else []


def parser_link_flags():
    return ["-Wl,--wrap=gumbo_parse_with_options", "-Wl,--wrap=gumbo_destroy_output"]


def build_litehtml(work, sanitize=True, jobs=4):
    """Return engine + first-party parser adapter objects (no KEEP workaround).

    Callers link these objects with parser_link_flags() and sanitizer_flags().
    Output lives under the supplied temporary directory. Set
    XJ380_BROWSER_HOST_OBJECTS to a temporary path to reuse unchanged objects
    across separate harnesses while iterating; dependency timestamps are checked.
    """
    cache = os.environ.get("XJ380_BROWSER_HOST_OBJECTS")
    work = Path(cache) / ("sanitized" if sanitize else "plain") if cache else Path(work)
    work.mkdir(parents=True, exist_ok=True)
    sources = [(path, "litehtml") for path in sorted((ENGINE / "src").glob("*.cpp"))]
    sources += [(path, "gumbo") for path in sorted((ENGINE / "src/gumbo").glob("*.c"))]
    sources += [(ROOT / "user/browser/browser_parser_memory.cpp", "adapter")]
    headers = list(ENGINE.rglob("*.h")) + [ROOT / "user/browser/browser_parser_memory.h"]
    header_stamp = max(path.stat().st_mtime_ns for path in headers)

    def compile_one(item):
        source, group = item
        output = work / (group + "_" + source.stem + ".o")
        compiler = os.environ.get("CXX", "g++") if source.suffix == ".cpp" else os.environ.get("CC", "gcc")
        language = "-std=c++17" if source.suffix == ".cpp" else "-std=c11"
        command = [compiler, language, "-O1", "-g", "-fno-pie", "-DLITEHTML_NO_THREADS"]
        if source.suffix == ".c":
            command += ["-DHAVE_CONFIG_H"]
        command += sanitizer_flags(sanitize) + include_flags() + ["-c", str(source), "-o", str(output)]
        stamp_file = output.with_suffix(".command")
        signature = "\n".join(command)
        if (output.exists() and stamp_file.exists() and stamp_file.read_text() == signature
                and output.stat().st_mtime_ns >= max(header_stamp, source.stat().st_mtime_ns)):
            return output
        result = subprocess.run(command, text=True, capture_output=True)
        if result.returncode:
            raise RuntimeError(str(source) + "\n" + result.stderr)
        stamp_file.write_text(signature)
        return output

    with ThreadPoolExecutor(max_workers=jobs) as pool:
        return list(pool.map(compile_one, sources))
