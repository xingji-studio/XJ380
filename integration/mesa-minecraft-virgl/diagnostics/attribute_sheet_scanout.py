#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Join full-scene sheet completions to the pinned VirGL draw fences."""

from collections import Counter

from attribute_scanout import OUTPUT, stats


FULL_PIXELS = 1280 * 768
SHEET = 'sheet frame:'
DIRECT_FRAME = {
    'rects': 1, 'damage_px_sum': FULL_PIXELS, 'selected_cpu': 0, 'selected_managed_sync': 0,
    'selected_managed_async': 0, 'selected_direct_gpu': 1, 'ready': 1, 'published': 0,
    'present_calls': 0, 'publish_us': 0, 'present_call_us': 0, 'direct_api_ok': 1, 'direct_presents': 1,
    'fallback': 0, 'compose_fail': 0, 'publish_fail': 0, 'all_output_steps_ok': 1,
}
FRAME_FIELDS = DIRECT_FRAME.keys() | {
    'seq', 'requests', 'request_span_us', 'queue_us', 'request_to_frame_done_us', 'wall_us',
    'compose_us', 'direct_api_us', 'yield_non_cpu',
}


def sheet_frame(line):
    fields = {}
    for token in line[len(SHEET):].split():
        key, separator, value = token.partition('=')
        if not key or not separator or not value or key in fields:
            return None
        fields[key] = value
    if not FRAME_FIELDS <= fields.keys():
        return None
    if any(not fields[key].isascii() or not fields[key].isdecimal() for key in FRAME_FIELDS):
        return None
    return {key: int(fields[key]) for key in FRAME_FIELDS}


def sheet_intervals(guest):
    previous, outputs = None, []
    for line in guest.splitlines():
        if line.startswith(SHEET):
            current = sheet_frame(line)
        elif line.startswith(('GRAPHICS_LOG_DROPPED ', 'GRAPHICS_LOG_LIMIT ')):
            current = None
        elif line.startswith('VIRGL_OUTPUT'):
            # Even a malformed or untraced output makes this interval ambiguous.
            outputs.append(OUTPUT.fullmatch(line))
            continue
        else:
            continue
        if outputs:
            yield previous, current, outputs
        previous, outputs = current, []
    if outputs:
        yield previous, None, outputs


def match_outcome(previous, frame, outputs, output):
    if len(outputs) != 1:
        return 'ambiguous_guest_output'
    if previous is None or frame is None:
        return 'missing_sheet_boundary'
    if previous['seq'] < 1 or frame['seq'] != previous['seq'] + 1:
        return 'nonconsecutive_sheet_frames'
    if (int(output[1]) != FULL_PIXELS or frame['requests'] == 0 or
            any(frame[key] != value for key, value in DIRECT_FRAME.items())):
        return 'other_sheet_path'
    if (frame['request_span_us'] > frame['queue_us'] or
            frame['request_to_frame_done_us'] - frame['queue_us'] - frame['wall_us'] not in (0, 1) or
            not frame['direct_api_us'] <= frame['compose_us'] <= frame['wall_us']):
        return 'inconsistent_sheet_timings'

    # On a0411a17 a full rectangle cannot enter the grouped retained update.
    # Its present API is inside refresh_part_sheet_compose, timed by compose_us.
    return {
        'first_request_to_start_us': frame['queue_us'],
        'latest_request_to_start_us': frame['queue_us'] - frame['request_span_us'],
        'frame_wall_us': frame['wall_us'],
        'compose_including_present_us': frame['compose_us'],
        'direct_present_inside_compose_us': frame['direct_api_us'],
        'frame_wall_outside_timed_calls_us': frame['wall_us'] - frame['compose_us'],
        'non_cpu_yields': frame['yield_non_cpu'],
    }


def summarize_sheet_scanouts(guest, draw_fences):
    outcomes = {}
    for previous, current, outputs in sheet_intervals(guest):
        for output in outputs:
            if output is None or (fence := int(output[5])) not in draw_fences:
                continue
            outcomes[fence] = ('duplicate_guest_output' if fence in outcomes
                               else match_outcome(previous, current, outputs, output))

    matched = [outcome for outcome in outcomes.values() if isinstance(outcome, dict)]
    rejected = Counter(outcome for outcome in outcomes.values() if isinstance(outcome, str))
    if missing := len(draw_fences) - len(outcomes):
        rejected['missing_guest_output'] = missing
    return {
        'matched': len(matched),
        'scanouts_in_sample': len(draw_fences),
        'excluded': dict(sorted(rejected.items())),
        'timings': {key: stats(row[key] for row in matched) for key in matched[0]} if matched else {},
        'scope': ('Only retained full-screen direct frames with consecutive sheet completions and one intervening '
                  'VirGL output matched by draw fence. Present API time is included in compose time. Time outside '
                  'the timed calls includes continuation waits and other guest work; it does not establish scheduler '
                  'delay, GPU idle, or the identity of the displayed window buffer.'),
    }
