"""Check the production native observation ledger, independent of GPU hardware."""
from pathlib import Path
import subprocess
import tempfile
import unittest

from ninja_compile import compile_with_ninja

ROOT = Path(__file__).resolve().parents[1]


class TrackerTests(unittest.TestCase):
    def test_submission_identity_and_lifetime(self):
        with tempfile.TemporaryDirectory(prefix="xj380-native-presentation-") as directory:
            work = Path(directory)
            program = work / "tracker"
            compile_with_ninja(work, ["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                     "-fsanitize=address,undefined", "-I", str(ROOT / "include"),
                                     str(ROOT / "tests/presentation_tracker.cpp"), "-o", str(program)])
            subprocess.run([str(program)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
