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
    wayland = Path(wayland)
    payload = wayland.read_bytes() if wayland.is_file() else b''
    if b'WAYLAND_FRAME_TIMING_SAVED' not in payload:
        raise ValueError(f'Missing or incorrect diagnostic binary: {wayland}')
    library = Path(library)
    if not library.is_file() or b'XJ3VSUB2' not in library.read_bytes():
        raise ValueError(f'Missing or incorrect diagnostic binary: {library}')
    return b'WAYLAND_SYNC_TIMING_SAVED' in payload


def require_fresh(listing):
    if any(name == SUBMIT or re.fullmatch(r'wayland-(frame|sync)-\d+\.bin', name) for name in names(listing)):
        raise ValueError('The donor image already contains a frame, sync or submit trace')


def names(listing):
    # debugfs ls -p emits inode/mode/uid/gid/name/size fields separated by '/'.
    return [line.split(b'/')[5].decode('ascii', errors='replace')
            for line in listing.splitlines() if line.startswith(b'/') and line.count(b'/') >= 6]


def read_traces(read, work, *, sync_timing=False):
    listing = names(read('ls -p ' + GAME))
    ledgers = [name for name in listing if re.fullmatch(r'wayland-frame-\d+\.bin', name)]
    if len(ledgers) != 1:
        raise ValueError('Expected one Wayland frame ledger on the stopped guest disk')
    traces = [(ledgers[0], b'XJ3WLFR1', 25, 32768 * 64 + 24), (SUBMIT, b'XJ3VSUB2', 25, 65536 * 40 + 24)]
    sync = [name for name in listing if re.fullmatch(r'wayland-sync-\d+\.bin', name)]
    expected_sync = [ledgers[0].replace('wayland-frame-', 'wayland-sync-')] if sync_timing else []
    if sync != expected_sync:
        raise ValueError('Unexpected or missing Wayland sync ledger on the stopped guest disk')
    if sync:
        # A run with no display sync requests can still have a valid empty ledger.
        traces.append((sync[0], b'XJ3WLSY1', 24, 32768 * 40 + 24))
    for name, magic, minimum, limit in traces:
        content = read('cat ' + GAME + '/' + name)
        if not content.startswith(magic) or not minimum <= len(content) <= limit:
            raise ValueError(f'Missing or invalid guest trace: {name}')
        with (work / name).open('xb') as stream:
            stream.write(content)
