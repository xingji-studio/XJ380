# SPDX-License-Identifier: Apache-2.0
"""Payload and readback helpers for the opt-in native Minecraft diagnostic."""

from pathlib import Path
import re


WAYLAND = '/apps/system/wayland/wayland.elf'
LIBRARY = '/usr/share/minecraft-client/1.20.4/xj380-virgl-timing.so'
GAME = '/users/guiapp/.local/share/minecraft/1.20.4'
SUBMIT = 'virgl-submit.bin'


def launcher_with_trace(launcher):
    mark = b'exec /usr/bin/java17 '
    if launcher.count(mark) != 1:
        raise ValueError('Expected a single exec of Java in the sealed launcher')
    return launcher.replace(mark, (
        f'export XJ380_VIRGL_SUBMIT_TIMELINE={GAME}/{SUBMIT}\n'
        f'export LD_PRELOAD="{LIBRARY}${{LD_PRELOAD:+ $LD_PRELOAD}}"\n\n'
    ).encode('ascii') + mark)


def validate_payloads(wayland, library):
    for path, marker in ((wayland, b'WAYLAND_FRAME_TIMING_SAVED'), (library, b'XJ3VSUB2')):
        if not Path(path).is_file() or marker not in Path(path).read_bytes():
            raise ValueError(f'Missing or incorrect diagnostic binary: {path}')


def require_fresh(listing):
    if any(name == SUBMIT or re.fullmatch(r'wayland-frame-\d+\.bin', name) for name in names(listing)):
        raise ValueError('The donor image already contains a frame or submit trace')


def names(listing):
    # debugfs ls -p emits inode/mode/uid/gid/name/size fields separated by '/'.
    return [line.split(b'/')[5].decode('ascii', errors='replace')
            for line in listing.splitlines() if line.startswith(b'/') and line.count(b'/') >= 6]


def read_traces(read, work):
    ledgers = [name for name in names(read('ls -p ' + GAME)) if re.fullmatch(r'wayland-frame-\d+\.bin', name)]
    if len(ledgers) != 1:
        raise ValueError('Expected one Wayland frame ledger on the stopped guest disk')
    for name, magic, limit in ((ledgers[0], b'XJ3WLFR1', 32768 * 64 + 24),
                               (SUBMIT, b'XJ3VSUB2', 65536 * 40 + 24)):
        content = read('cat ' + GAME + '/' + name)
        if not content.startswith(magic) or not 24 < len(content) <= limit:
            raise ValueError(f'Missing or invalid guest trace: {name}')
        with (work / name).open('xb') as stream:
            stream.write(content)
