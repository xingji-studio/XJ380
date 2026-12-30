#!/usr/bin/env python3
"""Build a standalone GUI executable for the XJ380 XUP generator.

Run this script with Windows Python to produce
``dist/XJ380-XUP-Builder.exe``. PyInstaller is intentionally an optional host
tool and is not part of the XJ380 build graph.
"""
from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "tools/xup_builder.py"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dist", type=Path, default=ROOT / "dist",
                        help="directory for the generated executable")
    parser.add_argument("--work", type=Path, default=ROOT / "build/xup-pyinstaller",
                        help="PyInstaller work directory")
    parser.add_argument("--console", action="store_true",
                        help="keep a console window for diagnostics")
    args = parser.parse_args(argv)
    if not SOURCE.is_file():
        parser.error(f"generator source is missing: {SOURCE}")
    if shutil.which("7z") is None and shutil.which("7z.exe") is None:
        print("warning: the generated program still requires 7z or 7z.exe on PATH", file=sys.stderr)
    try:
        import PyInstaller  # noqa: F401
    except ImportError:
        print("PyInstaller is required. Install it with: python -m pip install pyinstaller", file=sys.stderr)
        return 2
    args.dist.mkdir(parents=True, exist_ok=True)
    args.work.mkdir(parents=True, exist_ok=True)
    command = [sys.executable, "-m", "PyInstaller", "--noconfirm", "--clean", "--onefile",
               "--name", "XJ380-XUP-Builder", "--distpath", str(args.dist), "--workpath", str(args.work),
               "--specpath", str(args.work)]
    if not args.console:
        command.append("--windowed")
    command.append(str(SOURCE))
    completed = subprocess.run(command, cwd=ROOT)
    if completed.returncode:
        return completed.returncode
    suffix = ".exe" if sys.platform == "win32" else ""
    print(f"Created {args.dist / ('XJ380-XUP-Builder' + suffix)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
