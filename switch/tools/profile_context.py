#!/usr/bin/env python3
"""Report measured self/inclusive context without inventing call edges or CPU cycles."""
import argparse
from collections import Counter
import csv
import hashlib
import html
import json
from pathlib import Path
import re
import subprocess

from prof_regions import guest_anchors, read_snapshots


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('log', type=Path)
    p.add_argument('elf', type=Path)
    p.add_argument('--start', required=True, type=float)
    p.add_argument('--end', required=True, type=float)
    p.add_argument('--out', required=True, type=Path)
    a = p.parse_args()
    reports = read_snapshots(a.log, 0x14)
    before = [r for r in reports if r['seconds'] <= a.start]
    after = [r for r in reports if r['seconds'] <= a.end]
    if not before or not after:
        p.error('requested endpoints need complete snapshots')
    start, end = before[-1], after[-1]
    n = end['samples'] - start['samples']
    if n <= 0 or end['epoch'] != start['epoch']:
        p.error('need two increasing snapshots in the same process epoch')
    delta = {}
    for kind in ('S', 'I', 'P'):
        counts = Counter(end[kind])
        counts.subtract(start[kind])
        if any(v < 0 for v in counts.values()):
            p.error('histogram counters decreased')
        delta[kind] = {k: v for k, v in counts.items() if v}
    if sum(delta['S'].values()) != n or sum(delta['P'].values()) != n:
        p.error('incomplete self/PC histogram')
    if not delta['I'] or any(v > n for v in delta['I'].values()):
        p.error('missing or invalid inclusive histogram')
    nm = '/opt/devkitpro/devkitA64/bin/aarch64-none-elf-nm'
    symbols, named = {}, {}
    output = subprocess.check_output([nm, '-n', '-C', '--defined-only', str(a.elf)], text=True)
    for line in output.splitlines():
        fields = line.split(' ', 2)
        if len(fields) == 3 and fields[1] in 'TtWw':
            address, name = int(fields[0], 16), fields[2]
            named[name] = address
            if address not in symbols or len(name) < len(symbols[address]):
                symbols[address] = name
    text = a.log.read_text(errors='replace')
    # Use the existing capture's logged function anchors, not just matching filenames.
    anchors = guest_anchors(text)
    if not anchors or any(named.get(name) != address for name, address in anchors.items()):
        p.error('ELF does not match the logged guest-function anchors')
    rows = []
    for address in set(delta['S']) | set(delta['I']):
        name = '(outside module)' if address == 0xFFFFFFFF else symbols.get(address)
        if name is None:
            p.error(f'unresolved function-start offset {address:X}')
        s, i = delta['S'].get(address, 0), delta['I'].get(address, 0)
        if i < s:
            p.error('inclusive count is less than self count')
        rows.append(dict(offset=f'{address:X}', function=name, self_samples=s,
                         inclusive_samples=i, self_percent=100*s/n, inclusive_percent=100*i/n))
    rows.sort(key=lambda r: r['inclusive_samples'], reverse=True)
    # Retain later ten-second top lists as reported. These are truncated rankings,
    # not a complete call graph and not cumulative values to subtract.
    windows, current = [], None
    for line in text.splitlines():
        if 'prof: sampling ' in line:
            windows, current = [], None
        m = re.search(r'\[\s*([\d.]+)\].*prof: thread 14, last ([\d.]+) s: (\d+) samples', line)
        if m:
            current = dict(end_seconds=float(m[1]), duration_seconds=float(m[2]),
                           samples=int(m[3]), self=[], inclusive=[])
            windows.append(current)
        m = re.search(r'prof:\s+(self|incl)\s+([\d.]+)%\s+\+([0-9A-F]+) (.*)', line)
        if m and current:
            current['self' if m[1] == 'self' else 'inclusive'].append(
                dict(percent=float(m[2]), offset=m[3], function=m[4]))
        if current and 'prof: quality thread 14:' in line:
            current['quality'] = line.split('prof: ', 1)[1]
    later = [w for w in windows if w['end_seconds'] - w['duration_seconds'] >= 90]
    limits = [
        'Samples include waiting states; these are not CPU cycle percentages.',
        'Inclusive counts overlap through ancestors; do not add them as phase totals.',
        'The difference interval includes warmup; later rolling lists provide additional context.',
        'Rolling rankings are top lists, not complete histograms; an absent function is not zero.',
        'No dynamic caller/callee edges, full stack paths, call counts or loop iterations were captured.',
        'Function ancestry and static call sites cannot prove redundant work or a busy loop.',
        'Scene/camera matching and sampler overhead remain uncalibrated.',
    ]
    result = dict(samples=n, epoch=end['epoch'], start_seconds=start['seconds'],
                  end_seconds=end['seconds'], matching_guest_anchors=len(anchors),
                  log_sha256=hashlib.sha256(a.log.read_bytes()).hexdigest(),
                  elf_sha256=hashlib.sha256(a.elf.read_bytes()).hexdigest(),
                  functions=rows, later_rolling_windows=later, limitations=limits)
    a.out.mkdir(parents=True, exist_ok=True)
    (a.out/'context.json').write_text(json.dumps(result, indent=2)+'\n')
    with (a.out/'functions.csv').open('w') as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    table = ''.join('<tr><td>'+html.escape(r['function'])+'</td><td>'+str(r['self_samples'])+
        '</td><td>'+f"{r['self_percent']:.2f}"+'</td><td>'+str(r['inclusive_samples'])+
        '</td><td>'+f"{r['inclusive_percent']:.2f}"+'</td></tr>' for r in rows)
    page = '''<!doctype html><meta charset="utf-8"><title>Switch profile context</title>
<style>body{font:15px system-ui;margin:2rem;max-width:1200px}table{border-collapse:collapse;width:100%}
th,td{text-align:left;padding:.35rem;border-bottom:1px solid #ddd}th{cursor:pointer;position:sticky;top:0;background:#eee}
input{padding:.5rem;width:30rem}td:first-child{font-family:monospace}p,li{line-height:1.5}</style>
<h1>Measured Switch profile context</h1>'''
    page += f'<p>{n:,} samples, {start["seconds"]:.3f}–{end["seconds"]:.3f} seconds; {len(anchors)} matching guest anchors.</p>'
    page += '<ul>'+''.join('<li>'+html.escape(x)+'</li>' for x in limits)+'</ul>'
    page += '<p>Click a column to sort; filter by function or symbol.</p><input id="filter" placeholder="Filter functions">'
    page += '<table id="data"><thead><tr>'+''.join('<th>'+x+'</th>' for x in
        ['Function','Self samples','Self %','Inclusive samples','Inclusive %'])+'</tr></thead><tbody>'+table+'</tbody></table>'
    page += '''<script>
const table=document.querySelector('#data'),body=table.tBodies[0];
document.querySelector('#filter').oninput=e=>{for(const row of body.rows)row.hidden=!row.cells[0].textContent.toLowerCase().includes(e.target.value.toLowerCase());};
table.querySelectorAll('th').forEach((h,k)=>h.onclick=()=>{let dir=h.dataset.dir==='desc'?1:-1;h.dataset.dir=dir===1?'asc':'desc';[...body.rows].sort((a,b)=>dir*(k?Number(a.cells[k].textContent)-Number(b.cells[k].textContent):a.cells[k].textContent.localeCompare(b.cells[k].textContent))).forEach(r=>body.appendChild(r));});
</script>'''
    (a.out/'index.html').write_text(page)
    print(f'{n} samples; {len(rows)} functions; {len(later)} later rolling windows; {len(anchors)} matching anchors')
    for r in [r for r in rows if r['function'].startswith(('sub_', 'reg_sub_', '__imp__sub_'))][:20]:
        print(f"{r['inclusive_percent']:6.2f}% inclusive {r['self_percent']:5.2f}% self {r['function']}")


if __name__ == '__main__':
    main()
