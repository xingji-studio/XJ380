import subprocess
import sys
from pathlib import Path


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: refresh_manifest.py <manifest> <stamp>", file=sys.stderr)
        return 2

    result = subprocess.run([sys.executable, "tools/gen_ninja.py", "--out", sys.argv[1], "--fail-if-changed"])
    if result.returncode != 0:
        return result.returncode

    stamp = Path(sys.argv[2])
    stamp.parent.mkdir(parents=True, exist_ok=True)
    stamp.touch()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
