#!/usr/bin/env python3
"""Pass guest ESP through a private AArch64 entry on eligible direct calls."""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import subprocess

BODY = re.compile(
    r'^X86_FUNC\(__imp__(sub_[0-9A-F]{8})\) \{(.*?)^\}\n'
    r'X86_WEAK_ALIAS\(\1, __imp__\1\)$', re.M | re.S)

# Match only a straight-line store/call/reload sequence. Keep all context
# writes, including the caller's ESP store before potentially throwing calls.
EDGE = re.compile(
    r'ctx\.esp = x86_esp; '
    r'(?:(?:ctx\.e(?:bp|si|di) = x86_e\w+|ctx\.xmm\[\d\] = x86_xm\(x86_xmm\d\)); )*'
    r'(?P<call>(?P<name>sub_[0-9A-F]{8})\(ctx, base\);) '
    r'(?:(?:x86_e(?:ax|cx|dx|bx) = ctx\.e\w+|x86_fz = x86_fzmask\(ctx\.mxcsr\)); )*'
    r'(?P<load>x86_esp = ctx\.esp;)')
INIT = 'uint32_t x86_esp = ctx.esp;'
# No other function may have modified ctx.esp between entry and INIT.
PROLOGUE = re.compile(
    r'\s*(?:(?:X86_LOAD_FLAGS\(\);|uint32_t cf = 0, zf = 0, sf = 0, of = 0, pf = 0;|'
    r'uint32_t ca = 0, cb = 0;|\(void\)ca; \(void\)cb;|float fa = 0, fb = 0;|'
    r'\(void\)fa; \(void\)fb;|uint32_t x86_fz = x86_fzmask\(ctx\.mxcsr\);|'
    r'const uint32_t x86_frame = ctx\.esp;|try \{|uint32_t x86_e\w+ = ctx\.e\w+;)\s*)*')


def weak_aliases(nm, elf):
    text = subprocess.check_output([nm, '-n', elf], text=True)
    symbols = {name: (address, kind) for address, kind, name in
               re.findall(r'^(\w+) ([TW]) (\w+)$', text, re.M)}
    return {name for name, (address, kind) in symbols.items()
            if kind == 'W' and symbols.get('__imp__' + name) == (address, 'T')}


def declaration(name):
    return ('extern "C" __attribute__((noinline,visibility("hidden"))) uint32_t reg_'
            + name + '(X86Context& __restrict ctx, uint8_t* base, uint32_t sp)')


def transform(files, weak):
    eligible = set()
    for source in files.values():
        if 'X86_TRACED_FUNC(' in source or 'next_sp' in source or 'reg_sub_' in source:
            raise ValueError('expected untraced, unmodified hot partitions')
        matches = list(BODY.finditer(source))
        if len(matches) != source.count('X86_FUNC(__imp__'):
            raise ValueError('unrecognized translated body or alias')
        for match in matches:
            name, body = match.groups()
            if (name in weak and body.count(INIT) == 1 and
                    PROLOGUE.fullmatch(body.partition(INIT)[0]) and
                    not re.search(r'\breturn\s+|\[.*\]\s*\(.*\)\s*\{', body)):
                eligible.add(name)

    used = Counter()

    def rewrite_edge(match):
        name = match['name']
        if name not in eligible:
            return match[0]
        used[name] += 1
        call = 'uint32_t next_sp = reg_' + name + '(ctx, base, x86_esp);'
        return match[0].replace(match['call'], call).replace(match['load'], 'x86_esp = next_sp;')

    def redirect(match):
        body = match[2]
        lines = (EDGE.sub(rewrite_edge, line) if 'X86_PUSHL(' in line else line
                 for line in body.splitlines(True))
        return match[0].replace(body, ''.join(lines))

    changed = {path: BODY.sub(redirect, source) for path, source in files.items()}

    def split_entry(match):
        name, body = match.groups()
        if name not in used:
            return match[0]
        private = body.replace(INIT, 'uint32_t x86_esp = sp;').replace('return;', 'return ctx.esp;')
        wrapper = match[0].replace(body, '\n\t(void)reg_' + name + '(ctx, base, ctx.esp);\n')
        return declaration(name) + ' {' + private + '\treturn ctx.esp;\n}\n' + wrapper

    declarations = ''.join(declaration(name) + ';\n' for name in sorted(used))
    for path, source in changed.items():
        first, rest = BODY.sub(split_entry, source).split('\n', 1)
        if first != '#include "x86_recomp_shared.h"':
            raise ValueError(f'unexpected partition header in {path}')
        changed[path] = first + '\n' + declarations + rest
    return changed, used


def guard_indirect(files, changed, weak, mapping, profile):
    """Specialize observed sc3 targets, retaining the original cached dispatch on a miss."""
    if hashlib.sha256(mapping).hexdigest() not in (profile['mapping_sha256'], profile.get('fresh_mapping_sha256')):
        raise ValueError('indirect profile requires the matching sc3 function map')
    table, continuations = mapping.decode().split('const uint32_t X86Continuations[] = {')
    blocked = {int(a, 16) for a in re.findall(r'0x(\w+)u,', continuations.split('};')[0])}
    targets = {t for choices in profile['sites'].values() for t in choices}
    addresses = {int(t, 16): [] for t in targets}
    for addr, symbol in re.findall(r'\{0x(\w+)u, (\w+)\}', table):
        if int(addr, 16) in addresses:
            addresses[int(addr, 16)].append(symbol)
    for t in targets:
        if (not re.fullmatch('[0-9A-F]{8}', t) or int(t, 16) in blocked or
                addresses[int(t, 16)] != ['sub_' + t]):
            raise ValueError(f'not a unique function entry: {t}')

    bodies = {name[4:]: body for source in files.values() for name, body in BODY.findall(source)}
    inline = set(profile['inline'])
    for t in inline:
        body = bodies.get(t, '')
        if (t not in targets or 'sub_' + t not in weak or not body or len(body.splitlines()) >= 45 or
                re.search(r'x86_icall|call |static |X86_FUNC|sub_|asm|try |throw', body)):
            raise ValueError(f'unsafe indirect leaf: {t}')

    sites = profile['sites']
    guarded = set(inline)
    hits = Counter()
    call = re.compile(r'x86_icall_site\(ctx, base, t, &x86_icache\[\d+\]\);')
    result = {}
    for path, source in changed.items():
        lines = source.splitlines(True)
        helpers = {}
        for i, line in enumerate(lines):
            pc = re.match(r'\s*// ([0-9A-F]{8}) call ', line)
            if not pc or pc[1] not in sites:
                continue
            hits[pc[1]] += 1
            guards = []
            for t in sites[pc[1]]:
                if t in inline:
                    helpers[t] = (f'static inline __attribute__((always_inline)) void leaf_{t}'
                                  '(X86Context& __restrict ctx, uint8_t* base) {' + bodies[t] + '}\n')
                fn = ('leaf_' if t in inline else 'sub_') + t
                guards.append(f'if (t == 0x{t}u) {{ ctx.last_icall = t; {fn}(ctx, base); }} else ')
            lines[i + 1], n = call.subn(lambda m: ''.join(guards) + '{ ' + m[0] + ' }', lines[i + 1])
            if n != 1:
                raise ValueError(f'unrecognized indirect call at {pc[1]}')
        result[path] = lines[0] + ''.join(helpers.values()) + ''.join(lines[1:])
    if hits != Counter({pc: 1 for pc in sites}):
        raise ValueError('indirect call sites missing or duplicated')
    changed.update(result)
    return {'sub_' + t for t in guarded}


def inline_leaves(changed, used):
    """Inline only already verified private entries with no nested guest calls."""
    leaves = {}
    for source in changed.values():
        for match in re.finditer(r'^extern "C" [^\n]*?uint32_t reg_(sub_[0-9A-F]{8})\([^\n]*?\) \{(.*?)^\}',
                                 source, re.M | re.S):
            name, body = match.groups()
            if name not in used or not match[0].startswith(declaration(name) + ' {'):
                continue
            if len(body.splitlines()) > 100 or re.search(r'x86_icall|call |static |X86_FUNC|sub_|asm|try |throw', body):
                continue
            leaves[name] = ('static inline __attribute__((always_inline)) uint32_t local_' + name +
                            '(X86Context& __restrict ctx, uint8_t* base, uint32_t sp) {' + body + '}\n')

    counts = Counter()
    for path, source in changed.items():
        first, rest = source.split('\n', 1)
        definitions = {}

        def replace(match):
            name = match[1]
            if name not in leaves:
                return match[0]
            definitions[name] = leaves[name]
            counts[name] += 1
            return 'next_sp = local_' + name + '('

        rest = re.sub(r'next_sp = reg_(sub_[0-9A-F]{8})\(', replace, rest)
        changed[path] = first + '\n' + ''.join(definitions.values()) + rest
    return counts


def add_mesh_cull(files, changed, used):
    """Use the original epilogue for the primary static mesh call only."""
    name = 'sub_0019D5D1'
    matches = [(path, m[2]) for path, source in files.items()
               for m in BODY.finditer(source) if m[1] == name]
    if len(matches) != 1 or name not in used:
        raise ValueError('expected one eligible sc3 static mesh function')
    path, body = matches[0]
    # The branch depends on the exact guest stack layout and control flow.
    digest = '119ba7d01a66de42a703ff2964b7522b9c3f58a433164e906b3a002a28ad36d9'
    site = '\t// 0019D5FB mov eax, [ebp+0x60]'
    if hashlib.sha256(body.encode()).hexdigest() != digest or changed[path].count(site) != 1:
        raise ValueError('unrecognized sc3 static mesh translation')
    guard = """\tif (X86_MEM32(sp) == 0x20EBF1u && !X86_MEM32(sp + 28)) {
        uint32_t object = X86_MEM32(sp + 4), view = X86_MEM32(sp + 8);
        if (object && view && OutsideMeshView(base + object, base + view)) goto loc_0019DF84;
    }
"""
    # Embed the helper so editing it invalidates the partition's object.
    first, rest = changed[path].split('\n', 1)
    helper = Path(__file__).with_name('mesh_cull.h').read_text()
    changed[path] = first + '\n' + helper + rest.replace(site, guard + site)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('elf', type=Path)
    parser.add_argument('--nm', required=True)
    parser.add_argument('--verify', action='store_true')
    parser.add_argument('--mesh-cull', action='store_true')
    parser.add_argument('--inline-leaves', action='store_true')
    parser.add_argument('--indirect-profile', type=Path)
    args = parser.parse_args()
    manifest = args.output / 'esp_calls.json'
    guards = args.output / 'indirect_leaves.json'
    weak = weak_aliases(args.nm, args.elf)
    if args.verify:
        missing = set(json.loads(manifest.read_text())) - weak
        if args.indirect_profile:
            missing.update(set(json.loads(guards.read_text())) - weak)
        if missing:
            parser.error(f'private entry would bypass an override: {sorted(missing)}')
        return
    if args.source.resolve() == args.output.resolve():
        parser.error('use a separate output directory')
    files = {f.name: f.read_text() for f in args.source.glob('x86_recomp.hot.*.cpp')}
    changed, used = transform(files, weak)
    if args.mesh_cull:
        add_mesh_cull(files, changed, used)
    if args.inline_leaves:
        counts = inline_leaves(changed, used)
        print(f'Inlined {len(counts)} translated leaves at {sum(counts.values())} direct call sites')
    if args.indirect_profile:
        guarded = guard_indirect(files, changed, weak, (args.source / 'x86_func_mapping.cpp').read_bytes(),
                                 json.loads(args.indirect_profile.read_text()))
    if not used:
        parser.error('no eligible direct calls in hot partitions')
    args.output.mkdir(parents=True, exist_ok=True)
    for name, text in changed.items():
        path = args.output / name
        if not path.exists() or path.read_text() != text:
            path.write_text(text)
    if args.indirect_profile:
        guards.write_text(json.dumps(sorted(guarded)) + '\n')
    manifest.write_text(json.dumps(used, sort_keys=True, indent=2) + '\n')
    print(f'ESP argument and return enabled for {sum(used.values())} calls to {len(used)} functions')


if __name__ == '__main__':
    main()
