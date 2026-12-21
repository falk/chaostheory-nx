#!/usr/bin/env python3
"""Measure complete deko3d intervals while replaying lighthouse_walk.pad."""
import argparse
from pathlib import Path
import re

PAD = Path(__file__).resolve().parents[1] / 'tests/lighthouse_walk.pad'
PRESS = re.compile(r'\[\s*([\d.]+)\].*input: script press at ([\d.]+) s, frame (\d+)')
FPS = re.compile(r'\[\s*([\d.]+)\].*deko3d: ([\d.]+) fps .*? (\d+) draws .*? (\d+) shaders ')
TIMES = re.compile(r'frame ms p50 .*?p99 ([\d.]+) max ([\d.]+), (\d+) of (\d+) over 17.5 .*?gpu ([\d.]+) ms .*?title busy ([\d.]+)')


def summarize(log, pad):
    lines = [line.split() for line in pad.splitlines() if line.strip() and not line.startswith('#')]
    presses = PRESS.findall(log)
    if len(presses) != len(lines):
        raise ValueError(f'expected one full route with {len(lines)} events, got {len(presses)}')
    movement = [(float(event[0]), float(event[1]), float(row[0]), int(row[2]))
                for row, event in zip(lines, presses) if row[0][0].isdigit()]
    if not movement or any(abs(actual - requested) > 0.2 for _, actual, requested, _ in movement):
        raise ValueError('movement events absent or mistimed')
    start = movement[0][0]
    stop = movement[-1][0] + movement[-1][3] / 1000
    intervals = []
    captures = []
    report = None
    for line in log.splitlines():
        if match := FPS.search(line):
            report = tuple(map(float, match.groups()))
            resolution = None
        if 'deko3d: resolution ' in line:
            resolution = line.split('resolution ')[-1].strip()
        match = TIMES.search(line)
        if not match or report is None:
            continue
        end, fps, draws, shaders = report
        report = None
        p99, peak, slow, count, gpu, cpu = map(float, match.groups())
        if fps <= 0 or count <= 0 or slow > count:
            raise ValueError(f'invalid timing counters at {end}')
        if end > stop or end - count / fps < start:
            continue
        if resolution != '1280x720 (1.000)':
            raise ValueError(f'expected native 720p at {end}, got {resolution}')
        if capture := re.search(r'\(capture ([\d.]+)\)', line):
            captures.append(float(capture[1]) * count)
        intervals.append((count, count / fps, draws * count, cpu * count, gpu * count,
                          slow, shaders, peak, fps, p99, end))
    for previous, current in zip(intervals, intervals[1:]):
        if abs(current[-1] - previous[-1] - current[1]) > 0.25:
            raise ValueError('missing or overlapping timing intervals')
    if not intervals or sum(i[1] for i in intervals) < stop - start - 5:
        raise ValueError('insufficient timing coverage for the route')
    frames, seconds, draws, cpu, gpu, slow, shaders, *_ = map(sum, zip(*intervals))
    result = dict(frames=int(frames), fps=frames / seconds, draws=draws / frames,
                  cpu_ms=cpu / frames, gpu_ms=gpu / frames, over_17_5=int(slow),
                  worst_ms=max(i[7] for i in intervals), lowest_interval_fps=min(i[8] for i in intervals),
                  worst_interval_p99_ms=max(i[9] for i in intervals), shaders=int(shaders))
    if len(captures) == len(intervals):
        result['capture_ms'] = sum(captures) / frames
        if draws:
            result['capture_us_per_draw'] = 1000 * sum(captures) / draws
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('logs', type=Path, nargs='+')
    for path in parser.parse_args().logs:
        result = summarize(path.read_text(errors='replace'), PAD.read_text())
        print(path, *(f'{k}={round(v, 2)}' for k, v in result.items()))
