#!/usr/bin/env python3
"""Summarize CT_CPU_DIAG service counters inside an explicit steady-scene window."""
import argparse
import hashlib
import json
from pathlib import Path
import re

STAMP = re.compile(r'\[\s*(\d+\.\d+)\] \[(?:info|warn|error)\]')
CPU = re.compile(r'CPU service (\w+) (.*)')


def summarize(text, start, end):
    if not 0 <= start < end:
        raise ValueError('require 0 <= START < END')
    groups, seen, last, epoch = {}, set(), None, 0
    for line in text.splitlines():
        stamp, match = STAMP.search(line), CPU.search(line)
        if not stamp or not match:
            continue
        now = float(stamp[1])
        if last is not None and now < last:
            groups.clear()
            seen.clear()
            epoch += 1
        last = now
        name, data = match.groups()
        fields = dict(re.findall(r'(\w+)=([^\s]+)', data))
        if not start <= now <= end:
            continue
        try:
            valid, endpoint = int(fields['valid']), int(fields['end_ticks'])
            if valid not in (0, 1):
                raise ValueError('invalid validity flag')
            key = (name, endpoint)
            if key in seen:
                continue
            seen.add(key)
            group = groups.setdefault(name, dict(intervals=0, invalid=0, frames=0, cpu_seconds=0., wall_seconds=0.))
            if not valid:
                group['invalid'] += 1
                continue
            frames, cpu, wall, hz = (int(fields[k]) for k in ('frames', 'cpu_ticks', 'wall_ticks', 'tick_hz'))
            if frames <= 0 or wall <= 0 or hz <= 0 or cpu < 0 or int(fields['rc'], 16):
                raise ValueError('invalid service-counter interval')
            # The log prefix follows the query midpoint by its logging latency.
            # Keep only whole intervals; their start is an estimate in log time.
            interval_start = now - wall / hz
            if interval_start < start:
                continue
            group['intervals'] += 1
            group['frames'] += frames
            group['cpu_seconds'] += cpu / hz
            group['wall_seconds'] += wall / hz
            group.setdefault('start_seconds_estimated', interval_start)
            group['end_seconds'] = now
        except (KeyError, ValueError) as error:
            raise ValueError(f'malformed CPU service record: {line}') from error
    if last is None:
        raise ValueError('no CT_CPU_DIAG records found')
    if not groups:
        raise ValueError('no CPU service records in the selected window of the last process epoch')
    for group in groups.values():
        group['cpu_ms_per_frame'] = 1000 * group['cpu_seconds'] / group['frames'] if group['frames'] else None
        group['cpu_percent'] = 100 * group['cpu_seconds'] / group['wall_seconds'] if group['wall_seconds'] else None
    return dict(epoch=epoch, requested_start=start, requested_end=end, threads=groups, limits=[
        'Only whole service-counter intervals from the last process epoch are retained.',
        'Interval starts are estimated from the log prefix; logging latency affects scene-boundary alignment.',
        'CPU time is normalized by rendered frames; game and render threads can overlap and run ahead.',
        'Service-counter timing is not a PMU measurement; verify counter behavior on the target.',
        'Compare diagnostic enabled/disabled before using it in performance A/B runs.'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('start', type=float)
    parser.add_argument('end', type=float)
    parser.add_argument('--json', type=Path)
    args = parser.parse_args()
    result = summarize(args.log.read_text(errors='replace'), args.start, args.end)
    result['log_sha256'] = hashlib.sha256(args.log.read_bytes()).hexdigest()
    text = json.dumps(result, indent=2) + '\n'
    if args.json:
        args.json.write_text(text)
    print(text, end='')


if __name__ == '__main__':
    main()
