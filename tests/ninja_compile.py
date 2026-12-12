# SPDX-License-Identifier: Apache-2.0
"""Compile a disposable host regression through the project's guarded Ninja."""
from pathlib import Path
import shlex
import subprocess


ROOT = Path(__file__).resolve().parents[1]


def compile_with_ninja(work, command):
    manifest = work / 'build.ninja'
    manifest.write_text('rule compile\n  command = ' + shlex.join(command).replace('$', '$$') +
                        '\nbuild fixture: compile\ndefault fixture\n')
    subprocess.run([str(ROOT / 'ninja'), '-f', str(manifest)], cwd=work, check=True)
