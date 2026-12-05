#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Attribute pinned XSK2.1 VirGL operations during the Minecraft F3 sample."""

import argparse
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import re

from attribute_scanout import ATTACH, DETACH, DRAW, FLUSH, SET, host_fences, scanout_sample, stats, unix_ns, us
from qemu_trace_window import LOG_NAME, WINDOW_EVENTS


SUBMIT = re.compile(r'ctx (0x[0-9a-f]+), size (\d+)')
BIND = re.compile(r'ctx 0x1, res (0x[0-9a-f]+)')
NS_PER_SECOND = 1_000_000_000


def sample_window(measurement, pid):
    gate = measurement['trace_window']
    if (gate['qemu_pid'] != pid or tuple(gate['events']) != WINDOW_EVENTS or
            any(key.endswith('_error') for key in gate)):
        raise ValueError('Trace control failed or used a different QEMU process')
    start, end = measurement['start_ns'], measurement['end_ns']
    if not (gate['enable_started']['host_ns'] <= gate['enabled']['host_ns'] <= start < end <=
            gate['disable_started']['host_ns'] <= gate['disabled']['host_ns']):
        raise ValueError('Trace was not enabled throughout sampling')
    wall = gate['disable_started']['host_ns'] - gate['enabled']['host_ns']
    elapsed = gate['disable_started']['monotonic_ns'] - gate['enabled']['monotonic_ns']
    if abs(wall - elapsed) > 100_000_000:
        raise ValueError('Host clock changed during sampling')
    if not (59.9 <= (end - start) / NS_PER_SECOND <= 60.1 and measurement['complete_scene_samples'] and
            measurement['f3_summary']['chunks'] == [383] and
            measurement['f3_summary']['count'] == measurement['f3_summary']['quiet'] == 20):
        raise ValueError('Sample does not contain the pinned steady scene for 60 seconds')
    return start, end


def completed(row):
    return row and row.start and row.reply and row.start <= row.enqueued <= row.reply


def in_window(first, last, start, end):
    return unix_ns(first) >= start and unix_ns(last) < end


def coverage_ns(intervals, start, end):
    cursor = start
    total = 0
    for first, last in sorted(intervals):
        first, last = max(first, start, cursor), min(last, end)
        if first < last:
            total += last - first
            cursor = last
    return total


def submit_timing(items):
    return {'count': len(items), 'entry_to_reply_us': stats(us(row.start, row.reply) for row in items),
            'handler_us': stats(us(row.start, row.enqueued) for row in items),
            'fence_us': stats(us(row.enqueued, row.reply) for row in items)}


def capture_sample(fences, key):
    attach, copy, detach = (fences.get(key + offset) for offset in range(3))
    if not all(map(completed, (attach, copy, detach))) or (
            attach.command, copy.command, detach.command) != (ATTACH, DRAW, DETACH):
        return None
    bound, unbound = BIND.fullmatch(attach.args), BIND.fullmatch(detach.args)
    submit = SUBMIT.fullmatch(copy.args)
    # In the pinned baseline, capture_image attaches the source to context 1,
    # submits one copy or flipped blit, then detaches the same source. These
    # packets are 56 and 88 bytes; other context 1 submits are desktop work.
    if (not bound or not unbound or bound[1] != unbound[1] or not submit or
            submit[1] != '0x1' or int(submit[2]) not in (56, 88) or
            not (attach.reply <= copy.start and copy.reply <= detach.start)):
        return None
    return bound[1], attach, copy, detach


def summarize_sample(work, measurement_file=None):
    def read(name):
        return json.loads((work / name).read_text())

    measurement_file = measurement_file or work / 'measurement.json'
    measurement = json.loads(measurement_file.read_text())
    pid = read('live-verified.json')['pid']
    start, end = sample_window(measurement, pid)
    data = (work / LOG_NAME).read_bytes()
    fences = host_fences(data.decode('ascii'))
    sequences, captures, submits = [], [], defaultdict(list)
    rejected_scanouts = Counter()
    spans = []
    for key, fence in fences.items():
        if completed(fence):
            spans.append((unix_ns(fence.start), unix_ns(fence.reply)))
        if fence.command == DRAW and completed(fence) and in_window(fence.start, fence.reply, start, end):
            if match := SUBMIT.fullmatch(fence.args):
                submits[match[1]].append(fence)
        if fence.command == SET and fence.start and in_window(fence.start, fence.enqueued, start, end):
            row, error = scanout_sample(fences, key - 1)
            if error:
                rejected_scanouts[error] += 1
            elif not in_window(fences[key - 1].start, fences[key + 1].reply, start, end):
                rejected_scanouts['edge_of_sample'] += 1
            elif row['flush_size'] != '1280x768':
                rejected_scanouts['other_display_size'] += 1
            else:
                sequences.append((row, fences[key - 1], fences[key + 1]))
        if fence.command == ATTACH and (capture := capture_sample(fences, key)):
            if in_window(capture[1].start, capture[3].reply, start, end):
                captures.append(capture)
    if not sequences or not captures:
        raise ValueError('Trace lacks complete scanout or capture sequences in the sample')
    sequences.sort(key=lambda row: row[2].reply)
    captures.sort(key=lambda row: row[2].reply)

    rows = [row for row, _, _ in sequences]
    scanout_us = {key: stats(row[key] for row in rows) for key in rows[0] if key.endswith('_us')}
    scanout_us['draw_entry_to_flush_reply'] = stats(us(draw.start, flush.reply) for _, draw, flush in sequences)
    capture_us = {
        'attach_to_reply': stats(us(attach.start, attach.reply) for _, attach, _, _ in captures),
        'copy_to_reply': stats(us(copy.start, copy.reply) for _, _, copy, _ in captures),
        'detach_to_reply': stats(us(detach.start, detach.reply) for _, _, _, detach in captures),
        'attach_entry_to_detach_reply': stats(us(attach.start, detach.reply) for _, attach, _, detach in captures),
    }
    report = {'qemu_pid': pid, 'trace_sha256': hashlib.sha256(data).hexdigest(), 'start_ns': start, 'end_ns': end,
              'scene_host_uncontended': measurement['eligible'], 'instrumented_f3': measurement['f3_summary'],
              'scope': 'Host elapsed times. The traced F3 sample is for diagnosis, not a candidate FPS comparison.'}
    seconds = (end - start) / NS_PER_SECOND
    report['scanout'] = {'matched': len(rows), 'per_second': round(len(rows) / seconds, 2),
                         'excluded': dict(rejected_scanouts),
                         'resources': dict(Counter(row['scanout_resource'] for row in rows)), 'timing_us': scanout_us}
    report['capture_shaped_sequences'] = {
        'matched': len(captures), 'per_second': round(len(captures) / seconds, 2),
        'copies_by_source': dict(Counter(row[0] for row in captures)),
        'timing_us': capture_us,
        'scope': 'Matches the pinned context 1 attach/copy/detach pattern. The trace does not record source dimensions.'}
    report['context_submits'] = {
        context: submit_timing(items) for context, items in sorted(submits.items())}
    for context, items in submits.items():
        if int(context, 16) <= 2:
            continue
        by_size = defaultdict(list)
        for row in items:
            size = int(SUBMIT.fullmatch(row.args)[2])
            bucket = ('under_4_kib' if size < 4096 else '4_to_256_kib' if size < 262144 else 'at_least_256_kib')
            by_size[bucket].append(row)
        report['context_submits'][context]['by_size'] = {bucket: submit_timing(rows)
                                                        for bucket, rows in by_size.items()}
    gap_sets = {
        'scanout_flush_replies': [flush.reply for _, _, flush in sequences],
        'capture_copy_replies': [copy.reply for _, _, copy, _ in captures],
    }
    report['reply_intervals_us'] = {}
    report['longest_intervals'] = {}
    submit_spans = {context: [(unix_ns(row.start), unix_ns(row.reply)) for row in items]
                    for context, items in submits.items()}
    for kind, times in gap_sets.items():
        intervals = [(unix_ns(first), unix_ns(last)) for first, last in zip(times, times[1:])]
        if not intervals:
            continue
        report['reply_intervals_us'][kind] = stats((last - first) // 1000 for first, last in intervals)
        longest = sorted(intervals, key=lambda row: row[1] - row[0], reverse=True)[:5]
        report['longest_intervals'][kind] = [
            {'start_ns': first, 'end_ns': last, 'duration_ms': (last - first) / 1e6,
             'observed_fenced_command_span_union_ms': coverage_ns(spans, first, last) / 1e6,
             'observed_submit_span_union_ms_by_context': {
                 context: coverage_ns(spans_by_context, first, last) / 1e6
                 for context, spans_by_context in sorted(submit_spans.items())}}
            for first, last in longest]
    report['observed_fenced_command_span_union_ms'] = coverage_ns(spans, start, end) / 1e6
    return report


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('run_directory', type=Path)
    parser.add_argument('--measurement', type=Path, help='Archived measurement from the same QEMU process')
    args = parser.parse_args()
    print(json.dumps(summarize_sample(args.run_directory, args.measurement), indent=2))
