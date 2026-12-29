"""The shaders found by all_shaders.py to text (GLSL, the language they are usually written in). Run by all.sh, inside WSL.
    convert.py <build/m6>
Reads shaders/<area>/, writes blobs/, glsl/, pairs.json. Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import json, shutil, subprocess, sys
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
O = Path(sys.argv[1]); B, G = O / 'blobs', O / 'glsl'
for d in (B, G): d.mkdir(exist_ok=True)
# number formats that stay whole numbers in the shader: 1 signed, 2 unsigned (NVNformat; the rest arrives as floats)
UINT = {0x03, 0x08, 0x0B, 0x0F, 0x14, 0x17, 0x1B, 0x20, 0x23, 0x27, 0x2C, 0x2F, 0x3E, 0x6F}
SINT = {0x04, 0x09, 0x0C, 0x10, 0x15, 0x18, 0x1C, 0x21, 0x24, 0x28, 0x2D, 0x30, 0x70}
# flag 1 below: the game's pictures have their first row where the Wii U has its last (depth already runs from 0 to 1, as here)
kind = lambda f: 2 if f in UINT else 1 if f in SINT else 0
index, pairs = {}, defaultdict(Counter)
for a in sorted(p for p in (O / 'shaders').iterdir() if (p / 'pairs.txt').exists()):
    for l in (a / 'index.txt').read_text().splitlines():
        s, h, off, size, *local = l.split()
        index[s, h] = dict(const_offset=int(off), const_size=int(size), local=[int(x) for x in local])
        if not (B / f'{s}_{h}.bin').exists(): shutil.copyfile(a / f'{s}_{h}.bin', B / f'{s}_{h}.bin')
    for l in (a / 'pairs.txt').read_text().splitlines():
        t, v, f, n, attr, rt = l.split(' ')
        nums = lambda s: tuple(int(x) for x in s[1:].split(',') if x)
        r = nums(rt)
        pairs[t, v, f, tuple(map(kind, nums(attr))), tuple(map(kind, r[:-1]))][a.name] += int(n)
P = [dict(type=t, vs=v, fs=f, attr=a, rt=r, draws=dict(c)) for (t, v, f, a, r), c in pairs.items()]
g = [p for p in P if p['type'] == 'G' and int(p['fs'], 16)]; alone = [p for p in P if p['type'] == 'G' and not int(p['fs'], 16)]
def cli(rows):                                                 # rows of the converter's batch format, shared over the processors
    def one(k):
        t = O / f'batch{k}.tsv'; t.write_text('\n'.join('\t'.join(r) for r in rows[k::8]) + '\n')
        out = subprocess.run([str(O / 'maxwell_cli'), 'batch', str(t)], capture_output=True, text=True).stdout.splitlines(); t.unlink()
        return [json.loads(l) for l in out]
    with ThreadPoolExecutor(8) as ex: parts = list(ex.map(one, range(8)))
    out = [None] * len(rows)
    for k, part in enumerate(parts): out[k::8] = part
    return out
csv = lambda v: ','.join(map(str, v))
row = lambda s, h, flags, mask, a, r, to: [str(B / f'{s}_{h}.bin'), s, f"{index[s, h]['const_offset']:x}", flags, f'{mask:x}', csv(a), csv(r), str(to)]
times = Counter((p['vs'], p['fs']) for p in g + alone); assert max(times.values()) == 1, 'a pair with two sorts of inputs'
for p in g + alone: p['id'] = f"{p['vs']}_{p['fs']}"
vs = cli([row('vs', p['vs'], '1', 0, p['attr'], (), G / f"{p['id']}.vert") for p in g + alone])
for p, m in zip(g + alone, vs): p['vs_meta'] = m
fs = cli([row('fs', p['fs'], '1', p['vs_meta'].get('out_attr_mask', 0xFFFFFFFF), (), p['rt'], G / f"{p['id']}.frag") for p in g])
for p, m in zip(g, fs): p['fs_meta'] = m
c = [p for p in P if p['type'] == 'C']
for p in c: p['id'] = f"c{p['vs']}"
for p, m in zip(c, cli([row('cs', p['vs'], '0', 0, (), (), G / f"{p['id']}.comp") for p in c]) if c else ()): p['cs_meta'] = m; p['local'] = index['cs', p['vs']]['local']
(O / 'pairs.json').write_text(json.dumps(P))
print(len({p['vs'] for p in g + alone}), 'vertex and', len({p['fs'] for p in g}), 'pixel shaders in', len(g), 'pairs;', len(alone), 'vertex shaders alone;', len(c), 'compute')
print('per area:', {a: sum(a in p['draws'] for p in g + alone) for a in sorted({a for p in P for a in p['draws']})})
M = [m for p in P for m in (p.get('vs_meta'), p.get('fs_meta'), p.get('cs_meta')) if m]
print('converted to GLSL:', sum(m['ok'] for m in M), 'of', len(M)); print(Counter(m['error'][:90] for m in M if not m['ok']).most_common(8))
for f in ('uses_gmem', 'uses_gmem_store', 'uses_switch', 'uses_int64', 'uses_local', 'uses_subgroup', 'uses_discard', 'writes_depth', 'uses_rscale'): print(f'  {f}:', Counter(m['stage'] for m in M if m.get(f)) or 0)
print('  textures per pixel shader, most:', max(p['fs_meta'].get('tex_count', 0) for p in g), ' kinds:', Counter(t for m in M for t in m.get('tex_types', [])))
print('  instructions, pixel: middle', sorted(p['fs_meta'].get('num_insts', 0) for p in g)[len(g) // 2], 'most', max(p['fs_meta'].get('num_insts', 0) for p in g))
print('  constant buffers in a stage, most:', max(bin(m['cbuf_mask']).count('1') for m in M if m['ok']), ' indexed ones:', sum(bool(m.get('cbuf_dynamic')) for m in M))
print('  target kinds:', Counter(len(p['rt']) for p in g))
