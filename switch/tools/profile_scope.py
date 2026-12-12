#!/usr/bin/env python3
"""Measure the union of proposed rewrite targets in a folded game thread profile."""
import argparse
from collections import Counter
import json
import math
from pathlib import Path
import re


def symbol(name):
    match = re.fullmatch(r'(?:(?:__imp__|reg_)?sub_|0x)?([0-9a-fA-F]{8})', name)
    return 'sub_' + match[1].upper() if match else name


def measure(lines, targets):
    """Count each sample once, even with recursion or multiple targets on a stack."""
    targets = {symbol(t) for t in targets}
    total = 0
    leaves = Counter()
    seen = set()
    for i, line in enumerate(lines, 1):
        if not line.strip():
            continue
        path, count = line.rstrip().rsplit(' ', 1)
        n = int(count)
        if n <= 0 or not path:
            raise ValueError(f'invalid stack at line {i}')
        stack = [symbol(name) for name in path.split(';')]
        total += n
        matches = targets.intersection(stack)
        if matches:
            seen.update(matches)
            leaves[stack[-1]] += n
    if not total:
        raise ValueError('empty profile')
    own = sum(leaves.pop(t, 0) for t in targets)
    return total, own, leaves, targets - seen


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('profile', type=Path, help='directory with stacks.folded and timing.json')
    parser.add_argument('targets', nargs='+', help='guest addresses (8 hex digits) or exact symbols')
    args = parser.parse_args()
    try:
        ms = json.loads((args.profile / 'timing.json').read_text())['estimated_mean_frame_ms']
        if not math.isfinite(ms) or ms <= 0:
            raise ValueError('invalid mean frame time')
        with (args.profile / 'stacks.folded').open() as f:
            total, own, children, absent = measure(f, args.targets)
    except (OSError, KeyError, ValueError, TypeError) as exc:
        parser.error(str(exc))
    if absent:
        print('Absent from sampled stacks:', ', '.join(sorted(absent)))
    print(f'{total} samples weighted by {ms:.3f} ms/frame. Estimates include waits and sampling overhead.')
    print(' samples   ms/frame  scope')
    for name, count in [('inclusive union', own + sum(children.values())), ('self', own),
                        ('descendants', sum(children.values())), *children.most_common(10)]:
        print(f'{count:8d} {count * ms / total:10.3f}  {name}')


if __name__ == '__main__':
    main()
