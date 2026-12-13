#!/usr/bin/env python3
"""Export sampled symbol chains as folded stacks, an SVG flame graph and edge statistics.

Weights are samples, NOT instructions, CPU cycles, dynamic calls or iterations.
"""
import argparse
from collections import Counter
import csv
import hashlib
import json
from pathlib import Path
import re
import subprocess
import xml.etree.ElementTree as ET

from profile_hash import file_sha256


def parse(text, thread=0x14):
    blocks, current, epoch, last_end = [], None, 0, 0
    for line in text.splitlines():
        m = re.search(r'profchains: begin thread=([0-9A-F]+) start=(\d+) end=(\d+) accepted=(\d+) dropped=(\d+) paths=(\d+)', line)
        if m:
            tid, start, end, accepted, dropped, paths = int(m[1], 16), *map(int, m.groups()[1:])
            seq, tail, previous = 0, "", ()
            current = None
            if tid != thread:
                continue
            if start < last_end:
                epoch += 1
            if end < start or accepted + dropped != end - start:
                raise ValueError('invalid chain sample accounting')
            stamp = re.search(r'\[\s*([\d.]+)\]', line)
            current = dict(start=start, end=end, accepted=accepted, dropped=dropped,
                           expected_paths=paths, paths={}, fragments={}, epoch=epoch,
                           logged_seconds=float(stamp[1]) if stamp else None)
            continue
        if current is None or 'profchains:' not in line:
            continue
        if 'profchains: D ' in line:
            m = re.search(r'profchains: D (\d+) ([0-9a-f,;]+[,;])\.$', line)
            if not m or int(m[1]) != seq:
                raise ValueError('invalid or out-of-order chain data')
            seq += 1
            *records, tail = (tail + m[2]).split(';')
            if len(tail) > 2400:
                raise ValueError('oversized chain record')
            for record in records:
                keep, count, *suffix = (int(x, 16) for x in record.split(','))
                if (keep > len(previous) or not suffix or keep + len(suffix) > 258 or
                        not count or any(x > 0xffffffff for x in suffix)):
                    raise ValueError('invalid chain suffix')
                key = previous[:keep] + tuple(suffix)
                if key <= previous or key in current['paths']:
                    raise ValueError('unordered or duplicate chain row')
                current['paths'][key] = count
                previous = key
            continue
        m = re.search(r'profchains: C ([0-9A-F,]+) (\d+)', line)
        if m and current is not None:
            key = tuple(int(x, 16) for x in m[1].split(','))
            count = int(m[2])
            if not key or len(key) > 258 or count <= 0 or any(x > 0xffffffff for x in key):
                raise ValueError('invalid chain row')
            if key in current['paths']:
                raise ValueError('duplicate chain row')
            current['paths'][key] = count
        m = re.search(r'profchains: B id=(\d+) samples=(\d+) nodes=(\d+)', line)
        if m and current is not None:
            identity, count, nodes = map(int, m.groups())
            if identity in current['fragments'] or count <= 0 or not 1 <= nodes <= 258:
                raise ValueError('invalid fragment header')
            current['fragments'][identity] = dict(count=count, nodes=nodes, path=[])
        m = re.search(r'profchains: F id=(\d+) at=(\d+) path=([0-9A-F,]+)', line)
        if m and current is not None:
            identity, at = int(m[1]), int(m[2])
            part = [int(x,16) for x in m[3].split(',')]
            item = current['fragments'].get(identity)
            if item is None or at != len(item['path']) or any(x > 0xffffffff for x in part):
                raise ValueError('missing or out-of-order path fragment')
            item['path'].extend(part)
            if len(item['path']) > item['nodes']:
                raise ValueError('too many fragment nodes')
        m = re.search(r'profchains: Z id=(\d+)', line)
        if m and current is not None:
            item = current['fragments'].pop(int(m[1]), None)
            if item is None or len(item['path']) != item['nodes']:
                raise ValueError('incomplete fragmented path')
            key = tuple(item['path'])
            if key in current['paths']:
                raise ValueError('duplicate fragmented path')
            current['paths'][key] = item['count']
        m = re.search(r'profchains: end thread=([0-9A-F]+)', line)
        if m and current is not None:
            if int(m[1], 16) != thread:
                raise ValueError('chain end has wrong thread')
            if tail or current['fragments'] or len(current['paths']) != current['expected_paths'] or sum(current['paths'].values()) != current['accepted']:
                raise ValueError('incomplete chain export')
            blocks.append(current)
            last_end = current['end']
            current = None
    if not blocks:
        raise ValueError('no complete sampled-chain intervals')
    return [b for b in blocks if b['epoch'] == blocks[-1]['epoch']]


def select(blocks, skip):
    blocks = blocks[skip:]
    if not blocks:
        raise ValueError('no intervals remain after skipping warmup')
    paths = Counter()
    previous = blocks[0]['start']
    for block in blocks:
        if block['start'] != previous:
            raise ValueError('missing chain interval; cannot combine across gap')
        if block['dropped']:
            raise ValueError('chain capacity overflow; incomplete path coverage')
        paths.update(block['paths'])
        previous = block['end']
    if not paths:
        raise ValueError('no accepted samples')
    return blocks, paths


def svg(paths, names, filename):
    # A genuine measured prefix tree: no call edges inferred from flat histograms.
    root = dict(samples=0, children={})
    for path, count in paths.items():
        node = root
        node['samples'] += count
        for address in path:
            node = node['children'].setdefault(address, dict(samples=0, children={}))
            node['samples'] += count
    depth = max(map(len, paths))
    width, height = 1400, (depth + 1) * 22 + 60
    ET.register_namespace('', 'http://www.w3.org/2000/svg')
    ns = '{http://www.w3.org/2000/svg}'
    picture = ET.Element(ns+'svg', dict(width=str(width), height=str(height), viewBox=f'0 0 {width} {height}'))
    ET.SubElement(picture, ns+'text', x='10', y='20', style='font:14px sans-serif').text = 'Sampled symbol paths — samples, not calls or CPU cycles; adjacent duplicate symbols collapsed'

    def draw(node, x, span, level):
        at = x
        for address, child in sorted(node['children'].items()):
            part = span * child['samples'] / node['samples']
            y = height - 30 - level * 22
            group = ET.SubElement(picture, ns+'g')
            label = names[address]
            ET.SubElement(group, ns+'title').text = f"{label}: {child['samples']} samples ({100*child['samples']/root['samples']:.2f}% of total)"
            color = hashlib.sha256(label.encode()).digest()[0]
            ET.SubElement(group, ns+'rect', x=str(at), y=str(y), width=str(max(0, part-.3)), height='20', fill=f'hsl({color%55},75%,70%)')
            if part > 30:
                ET.SubElement(group, ns+'text', x=str(at+3), y=str(y+14), style='font:11px monospace').text = label[:max(1, int(part/7)-1)]
            draw(child, at, part, level+1)
            at += part
    draw(root, 0, width, 0)
    ET.ElementTree(picture).write(filename, encoding='unicode', xml_declaration=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('log', type=Path)
    p.add_argument('elf', type=Path)
    p.add_argument('--skip-intervals', type=int, default=0)
    p.add_argument('--out', type=Path, required=True)
    a = p.parse_args()
    if a.skip_intervals < 0:
        p.error('skip count must be nonnegative')
    text = a.log.read_text(errors='replace')
    blocks, paths = select(parse(text), a.skip_intervals)
    output = subprocess.check_output(['/opt/devkitpro/devkitA64/bin/aarch64-none-elf-nm', '-n', '-C', '--defined-only', str(a.elf)], text=True)
    names, aliases = {0xffffffff: '[unknown frame]'}, {}
    for line in output.splitlines():
        fields = line.split(' ', 2)
        if len(fields) == 3 and fields[1] in 'TtWw':
            address, name = int(fields[0], 16), fields[2]
            aliases[name] = address
            if address not in names or len(name) < len(names[address]):
                names[address] = name
    anchors = {name: int(address, 16) for address, name in re.findall(r'\+([0-9A-F]+) ((?:__imp__)?sub_[0-9A-F]{8})', text)}
    if not anchors or any(aliases.get(name) != address for name, address in anchors.items()):
        p.error('ELF does not match logged guest-function anchors')
    if any(address not in names for path in paths for address in path):
        p.error('chain contains an unresolved function-start offset')
    a.out.mkdir(parents=True, exist_ok=True)
    total = sum(paths.values())
    with (a.out/'stacks.folded').open('w') as f:
        for path, count in sorted(paths.items()):
            f.write(';'.join(names[x].replace(';', '；') for x in path)+f' {count}\n')
    edges = Counter()
    for path, count in paths.items():
        for caller, callee in set(zip(path, path[1:])):
            if 0xffffffff not in (caller, callee):
                edges[caller, callee] += count
    with (a.out/'edges.csv').open('w') as f:
        writer = csv.writer(f)
        writer.writerow(['caller', 'callee', 'sampled_adjacency', 'percent_of_samples'])
        for (caller, callee), count in edges.most_common():
            writer.writerow([names[caller], names[callee], count, 100*count/total])
    svg(paths, names, a.out/'flamegraph.svg')
    metadata = dict(samples=total, paths=len(paths), matching_anchors=len(anchors),
        intervals=[{k:v for k,v in b.items() if k not in ('paths','fragments')} for b in blocks],
        elf_sha256=file_sha256(a.elf),
        log_sha256=file_sha256(a.log),
        limits=['Weights are sampled symbol paths, not instructions, cycles, calls or loop iterations.',
                'Adjacent duplicate symbols collapse; recursive depth is not exact.',
                'Native frame pointers, LR, inlining and tail calls limit unwinding fidelity.',
                'Unknown frames are retained as gaps; edges are not joined across them.',
                'Export timestamps include logging latency; sample-index ranges define exact interval continuity.',
                'Sampling and chain bookkeeping overhead require a matched sampler-off timing run.'])
    (a.out/'metadata.json').write_text(json.dumps(metadata,indent=2)+'\n')
    print(f'{total} samples, {len(paths)} paths, {len(edges)} observed symbol adjacencies')


if __name__ == '__main__':
    main()
