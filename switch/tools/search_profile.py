#!/usr/bin/env python3
"""Summarize complete CT_PROFILE_SEARCHES snapshots, optionally a phase window."""
import argparse
import json
from pathlib import Path
import re


def snapshots(lines):
    reports = {}
    for line in lines:
        m = re.search(r'search-profile: (begin|row|end) (.*)', line)
        if not m:
            continue
        kind, tail = m.groups()
        fields = dict(word.split('=', 1) for word in tail.split())
        seq = int(fields.pop('snapshot'))
        r = reports.setdefault(seq, {'snapshot': seq, 'rows': {}})
        if kind == 'row':
            row = {k: (list(map(int, v.split(','))) if k == 'bins' else int(v, 16 if k in ('function', 'caller') else 10))
                   for k, v in fields.items()}
            key = row['function'], row['caller']
            assert len(row['bins']) == 8 and sum(row['bins']) == row['calls'], row
            assert 0 <= row['hits'] <= row['calls'] and 0 <= row['slots'] <= row['lengths'], row
            assert key not in r['rows'] or r['rows'][key] == row, 'conflicting duplicate row'
            r['rows'][key] = row
        elif kind == 'begin':
            begin = {k: int(v) for k, v in fields.items()}
            assert 'begin' not in r or r['begin'] == begin, 'conflicting duplicate begin'
            r['begin'] = begin
        else:
            r['end'] = True
    complete = []
    for _, r in sorted(reports.items()):
        if not r.get('end') or 'begin' not in r or len(r['rows']) != r['begin']['rows']:
            continue
        assert sum(row['calls'] for row in r['rows'].values()) + r['begin']['dropped'] == r['snapshot'], r
        complete.append(r)
    return complete


def summarize(reports, window=0):
    if not reports:
        raise ValueError('no complete search snapshots')
    end = reports[-1]
    if window and (window < 1 or len(reports) <= window):
        raise ValueError(f'need at least {window + 1} complete snapshots for this window')
    before = reports[-1-window] if window else None
    old = before['rows'] if before else {}
    assert old.keys() <= end['rows'].keys(), 'the full counter table cannot lose rows'
    rows = []
    for key, row in end['rows'].items():
        r = dict(row)
        for k in ('calls', 'hits', 'slots', 'lengths'):
            r[k] -= old.get(key, {}).get(k, 0)
            assert r[k] >= 0, 'counters cannot decrease'
        r['bins'] = [x - y for x, y in zip(r['bins'], old.get(key, {}).get('bins', [0]*8))]
        assert min(r['bins']) >= 0 and sum(r['bins']) == r['calls']
        assert r['hits'] <= r['calls'] and r['slots'] <= r['lengths']
        if not r['calls']:
            continue
        # max remains the cumulative maximum, not a maximum of this window.
        r['mean_length'] = r['lengths'] / r['calls']
        r['mean_logical_slots'] = r['slots'] / r['calls']
        r['hit_share'] = r['hits'] / r['calls']
        rows.append(r)
    start = before['snapshot'] if before else 0
    dropped = end['begin']['dropped'] - (before['begin']['dropped'] if before else 0)
    assert sum(r['calls'] for r in rows) + dropped == end['snapshot'] - start
    return {'start': start, 'end': end['snapshot'], 'dropped': dropped,
            'rows': sorted(rows, key=lambda r: (-r['slots'], r['function'], r['caller']))}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('log', type=Path)
    p.add_argument('--last-snapshots', type=int, default=0)
    p.add_argument('--json', type=Path)
    a = p.parse_args()
    result = summarize(snapshots(a.log.read_text(errors='replace').splitlines()), a.last_snapshots)
    if a.json:
        a.json.write_text(json.dumps(result, indent=2) + '\n')
    print(f"Calls {result['start']}..{result['end']}, dropped {result['dropped']}; slots are logical scalar search work, not NEON loads")
    print('function caller       calls  hit%   mean length  mean slots  cumulative max')
    for r in result['rows']:
        print(f"{r['function']:08X} {r['caller']:08X} {r['calls']:8} {100*r['hit_share']:5.1f} {r['mean_length']:12.2f} {r['mean_logical_slots']:11.2f} {r['max']:15}")


if __name__ == '__main__':
    main()
