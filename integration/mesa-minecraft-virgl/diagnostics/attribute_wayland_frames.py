#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Match native Wayland frame stages to the Java and QEMU VirGL traces."""

import argparse
from bisect import bisect_left, bisect_right
from collections import Counter, defaultdict
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import re
import struct

from attribute_minecraft_scanout import SUBMIT, capture_sample, coverage_ns, sample_window
from attribute_scanout import ATTACH, DRAW, host_fences, unix_ns
from attribute_submit_gaps import Host, MS, align, anchors_for_threads, guest_phases, metric_ms, read_guest
from minecraft_vsync import sample_errors
from qemu_trace_window import LOG_NAME


HEADER = struct.Struct('<8s4I')
SPAN = struct.Struct('<6Q4I')
CAPACITY = 32768


@dataclass(frozen=True)
class Frame:
    capture_start: int
    capture_end: int
    publish_start: int
    publish_end: int
    first_callback: int
    last_callback: int
    surface: int
    width: int
    height: int
    callbacks: int


def read_frames(data, java_pid, surface):
    if len(data) < HEADER.size:
        raise ValueError('Truncated Wayland frame header')
    magic, count, dropped, pid, width = HEADER.unpack_from(data)
    if (magic != b'XJ3WLFR1' or width != SPAN.size or not 1 < count <= CAPACITY or dropped or
            len(data) != HEADER.size + count * width):
        raise ValueError('Incomplete, overflowing or unrecognized Wayland frame ledger')
    if not pid or pid != java_pid:
        raise ValueError('Wayland peer and Java submission PIDs differ')
    frames = [Frame(*row) for row in SPAN.iter_unpack(data[HEADER.size:])]
    previous = 0
    for row in frames:
        if ((row.surface, row.width, row.height) != (surface, 854, 480) or not row.surface or
                not row.capture_start or row.capture_start < previous or
                not row.capture_start <= row.capture_end <= row.publish_start <= row.publish_end):
            raise ValueError('Wayland ledger changed surface/size or the guest clock went backwards')
        if row.callbacks:
            if (row.callbacks > 32 or not row.publish_end <= row.first_callback <= row.last_callback or
                    (row.callbacks == 1 and row.first_callback != row.last_callback)):
                raise ValueError('Invalid Wayland callback enqueue interval')
        elif row.first_callback or row.last_callback:
            raise ValueError('Callback timestamp on a frame with zero callbacks')
        previous = row.last_callback or row.publish_end
    return frames


def clock_match(groups, submits, start, end):
    submits = sorted(submits, key=lambda item: item.start)
    try:
        tid, anchors = anchors_for_threads(groups, submits)
        matched, fits = align(groups[tid], submits, anchors, start, end)
    except (AssertionError, ValueError) as error:
        raise ValueError('Could not match the Java submit stream to the QEMU game context') from error
    # A good aggregate ratio can hide an unmatched period around a long stall.
    # Check each five-second slice as well as the strict global ordering fit.
    by_slice = defaultdict(lambda: [0, 0])
    width = 5000 * MS
    for submit in submits:
        by_slice[(submit.start - start) // width][0] += 1
    for _, _, submit in matched:
        by_slice[(submit.start - start) // width][1] += 1
    slices = [by_slice[index] for index in range((end - start + width - 1) // width)]
    # Ignore a possible millisecond-scale tail after the 12 full slices.
    if (end - start) % width < 100 * MS and len(slices) > 12:
        slices.pop()
    fit = guest_phases(matched)
    if (not slices or any(total < 8 or good < .90 * total for total, good in slices) or
            len(matched) < .95 * len(submits) or not fit):
        raise ValueError('Insufficient Java/QEMU submit coverage or inconsistent clocks')
    lower, upper = fit['offset_feasible_range_ns']
    offset = fit['offset_used_ns']
    if not lower <= offset <= upper or upper - lower > 2 * MS:
        raise ValueError('Guest-to-host clock fit is too wide to attribute frame intervals')
    return tid, (lower, offset, upper), {
        'qemu_submits': len(submits), 'matched_submits': len(matched),
        'exact_orderings': fit['accepted_exact_orderings'], 'matched_per_five_seconds': slices,
        'offset_ns': offset, 'offset_range_ns': [lower, upper], 'slice_fits': fits,
    }


def validate_coverage(frames, captures, start, end, clock):
    lower, _, upper = clock
    if not (frames[0].capture_start + upper < start and frames[-1].capture_start + lower >= end):
        raise ValueError('Wayland ledger does not bracket the QEMU sampling window')
    sample = [row for row in frames if start <= row.capture_start + lower and
              (row.last_callback or row.publish_end) + upper < end]
    starts = [first for first, _ in captures]
    pairs = set()
    hits = 0
    for row in sample:
        candidates = [
            index for index in range(bisect_left(starts, row.capture_start + lower),
                                     bisect_right(starts, row.capture_end + upper))
            if max(lower, captures[index][1] - row.capture_end) <=
            min(upper, captures[index][0] - row.capture_start)
        ]
        if len(candidates) == 1 and candidates[0] not in pairs:
            pairs.add(candidates[0])
            hits += 1
    if len(sample) < 20 or hits < .95 * len(sample) or hits < .95 * len(captures):
        raise ValueError(f'Wayland capture coverage is too low: {hits}/{len(sample)} guest, '
                         f'{hits}/{len(captures)} QEMU')
    return sample, hits


def intervals(frames, submits):
    gaps = sorted(zip(frames, frames[1:]), key=lambda pair: pair[1].publish_end - pair[0].publish_end,
                  reverse=True)
    ends = [row.end for row in submits]
    starts = [row.start for row in submits]
    for before, after in gaps[:8]:
        first, last = before.publish_end, after.publish_end
        overlapping = submits[bisect_right(ends, first):bisect_left(starts, last)]
        yield {
            'guest_start_ns': first, 'guest_end_ns': last,
            'publish_interval_ms': (last - first) / MS,
            'before_next_capture_ms': (after.capture_start - first) / MS,
            'next_capture_ms': (after.capture_end - after.capture_start) / MS,
            'next_capture_return_to_publish_call_ms': (after.publish_start - after.capture_end) / MS,
            'next_publish_ms': (last - after.publish_start) / MS,
            'previous_frame_callbacks': before.callbacks,
            'previous_publish_to_last_enqueue_ms': ((before.last_callback - first) / MS
                                                     if before.callbacks else None),
            'previous_last_enqueue_to_next_capture_ms': ((after.capture_start - before.last_callback) / MS
                                                        if before.callbacks else None),
            'java_render_submit_overlap_ms': coverage_ns([(row.start, row.end) for row in overlapping],
                                                          first, last) / MS,
            'java_render_submits_in_interval': len(overlapping),
        }


def summarize(run):
    def read(name):
        return json.loads((run / name).read_text())

    launches = re.findall(r'MINECRAFT_CLIENT17_START version=1\.20\.4 platform=wayland demo=true pid=(\d+)',
                          (run / 'desktop-client.log').read_text(errors='replace'))
    serial = (run / 'serial.log').read_text(errors='replace')
    windows = re.findall(r'WAYLAND_WINDOW_FRAMES surface=(\d+) frames=(\d+) gpu=(\d+) cpu=(\d+) capture_reads=(\d+)',
                         serial)
    contexts = {int(ctx) for ctx, count in re.findall(r'render DRM: context=(\d+) submissions=(\d+)', serial)
                if int(count)}
    if len(launches) != 1 or len(windows) != 1 or len(contexts) != 1 or serial.count('WAYLAND_FRAME_TIMING_SAVED') != 1:
        raise ValueError('Expected one profiled Java client, native window, render context and saved ledger')
    surface, total, gpu, cpu, reads = map(int, windows[0])
    if not total or total != gpu or cpu or reads:
        raise ValueError('The window did not remain on the GPU presentation path')
    pid, groups = read_guest(run / 'virgl-submit.bin')
    ledger = run / f'wayland-frame-{pid}.bin'
    if pid != int(launches[0]) or not ledger.is_file():
        raise ValueError('Java launch, Wayland peer, and submission trace must belong to the same process')
    raw = ledger.read_bytes()
    frames = read_frames(raw, pid, surface)
    if len(frames) > gpu:
        raise ValueError('The ledger has more frames than the window published')
    vm, measurement = read('live-verified.json'), read('measurement.json')
    start, end = sample_window(measurement, vm['pid'])
    vsync = read('prepared.json').get('guest_vsync')
    if type(vsync) is not bool:
        raise ValueError('Missing Wayland arm swap setting')
    if errors := sample_errors(measurement, vm, vsync, traced=True):
        raise ValueError('Wayland frame window disqualified: ' + '; '.join(errors))
    trace = (run / LOG_NAME).read_bytes()
    fences = host_fences(trace.decode('ascii'))
    context, = contexts
    submits, captures = [], []
    for key, fence in fences.items():
        if not (fence.start and fence.reply and start <= unix_ns(fence.start) <= unix_ns(fence.enqueued)
                <= unix_ns(fence.reply) < end):
            continue
        if fence.command == DRAW and (details := SUBMIT.fullmatch(fence.args)) and int(details[1], 16) == context:
            submits.append(Host(unix_ns(fence.start), unix_ns(fence.enqueued), unix_ns(fence.reply),
                                int(details[2]), key))
        elif fence.command == ATTACH and (capture := capture_sample(fences, key)):
            finish = unix_ns(capture[3].reply)
            if finish < end:
                captures.append((unix_ns(fence.start), finish))
    tid, clock, matches = clock_match(groups, submits, start, end)
    sample, hits = validate_coverage(frames, sorted(captures), start, end, clock)
    return {
        'scope': 'Surface callback enqueue does not time the display sync reply, socket delivery or physical scanout. '
                 'Submit overlap is elapsed time, not a claim of causality.',
        'java_pid': pid, 'guest_render_tid': tid, 'qemu_pid': vm['pid'], 'game_context': context,
        'surface': surface, 'size': [854, 480], 'sample_ns': [start, end],
        'guest_vsync': vsync,
        'host_uncontended': measurement['eligible'], 'instrumented_f3': measurement['f3_summary'],
        'clock': matches, 'ledger_count': len(frames), 'frames_in_sample': len(sample),
        'capture_pairs': hits, 'qemu_capture_shaped_sequences': len(captures),
        'capture_ms': metric_ms([r.capture_end - r.capture_start for r in sample]),
        'capture_return_to_publish_call_ms': metric_ms([r.publish_start - r.capture_end for r in sample]),
        'publish_ms': metric_ms([r.publish_end - r.publish_start for r in sample]),
        'callbacks_per_frame': dict(sorted(Counter(r.callbacks for r in sample).items())),
        'publish_to_first_enqueue_ms': metric_ms([r.first_callback - r.publish_end for r in sample if r.callbacks]),
        'publish_intervals_ms': metric_ms([b.publish_end - a.publish_end for a, b in zip(sample, sample[1:])]),
        'publish_to_next_capture_start_ms': metric_ms(
            [b.capture_start - a.publish_end for a, b in zip(sample, sample[1:])]),
        'longest_publish_intervals': list(intervals(sample, groups[tid])),
        'sha256': {ledger.name: hashlib.sha256(raw).hexdigest(), LOG_NAME: hashlib.sha256(trace).hexdigest(),
                   'virgl-submit.bin': hashlib.sha256((run / 'virgl-submit.bin').read_bytes()).hexdigest()},
    }


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('run', type=Path)
    args = parser.parse_args()
    print(json.dumps(summarize(args.run), indent=2))
