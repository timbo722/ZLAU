"""The converted shaders (convert.py) to the Wii U's graphics chip, fixed up where needed, and packed into one file.
    latte.py <build/m6> <glslcompiler> [--opts]        (all.sh runs it, in WSL)
--pack only writes shaders.pak again. --texts <n> <folder>: only the texts of n pairs, for tests/test_lean.py. The shaders are made lighter where that changes nothing (lean.py); --plain leaves that out. --opts also uses the
converter's shortcuts that change the picture a little (fewer shadow samples and so on). Off unless asked for.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import hashlib, json, os, random, re, struct, subprocess, sys
from collections import Counter
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
sys.path[:0] = [str(Path(__file__).resolve().parent), str(Path(__file__).resolve().parents[2] / 'external/switch-wiiu-recomp/shaders')]
import cubes, dark, flow, halves, join, lean, pak, share, sun
import maxwell_to_latte as M
PLAIN = '--plain' in sys.argv
if not PLAIN and '--opts' not in sys.argv: lean.use(M)
def length(gsh):
    """How much of a compiled pixel program there is to do: steps, and 2 more for each jump (that is a guess: the chip changes to another part of the program)"""
    b = Path(gsh).read_bytes(); at = struct.unpack_from('>I', b, 4)[0]; w = ()
    while at < len(b):
        _, h, _, _, kind, n = struct.unpack_from('>4s5I', b, at)
        if kind == 7: w = struct.unpack_from('<%dI' % (n // 4), b, at + h)
        at += h + n
    n = i = 0
    while 2 * i + 1 < len(w):
        a, d = w[2 * i], w[2 * i + 1]; i += 1
        if d >> 29 & 1:
            k, end = 2 * (a & 0x3FFFFF), 2 * ((a & 0x3FFFFF) + (d >> 18 & 0x7F) + 1); lit = 0
            while k < end:
                x, y = w[k], w[k + 1]; k += 2
                for q, c in zip([x & 0x1FF, x >> 13 & 0x1FF] + ([y & 0x1FF] if y >> 15 & 7 else []), [x >> 10 & 3, x >> 23 & 3, y >> 10 & 3]):
                    if q == 253: lit = max(lit, c + 1)
                if x >> 31: n += 1; k += 2 * ((lit + 1) // 2); lit = 0
        else:
            n += 2 * (d >> 23 & 0x7F in (10, 13))               # (jump, else)
            if d >> 21 & 1: break
    return n
def shorter(t):
    """With the questions brought together (join.py) or as they came: whichever is shorter. Small ones cost nothing when the compiler does both ways and picks."""
    lean.JOINED = 0; r = M.compile_one_pair(t)
    if not lean.JOINED or not lean.JOIN: return r
    kept = Path(r['gsh_path']).read_bytes() if r['ok'] else None; n = length(r['gsh_path']) if r['ok'] else 1 << 30
    lean.JOIN = False
    try: q = M.compile_one_pair(t)
    finally: lean.JOIN = True
    if q['ok'] and (not r['ok'] or length(q['gsh_path']) <= n): return q | dict(asked='as it came')
    if r['ok']: Path(r['gsh_path']).write_bytes(kept)
    return r | dict(asked='once')
def one(t):
    try:
        r = shorter(t)
        if not r['ok'] and lean.STRAIGHT:                       # (then with the parts in a loop, as they came)
            lean.STRAIGHT = False
            try: r = shorter(t) | dict(looped=True)
            finally: lean.STRAIGHT = True
        if r['ok']: cubes.fix(r['gsh_path'])
        return r | dict(key=t['key'])
    except Exception as e: return dict(pair_id=t['pair_id'], ok=False, stage='script', error=repr(e))
def only_texts(t):
    """Only the texts, as they would go to the compiler (for tests/test_lean.py)"""
    read = lambda k: Path(t[k]).read_text(encoding='utf-8'); D = Path(t['pair_out_dir'])
    vs, v = M.sanitize_glsl_stage(read('vs_glsl_raw'), 'vs', t['vs_meta'], cb1_bytes=t['vs_cb1_bytes'], enable_opts=t['enable_opts'], shader_hash=t['vs_hash'])
    ps, p = M.sanitize_glsl_stage(read('ps_glsl_raw'), 'fs', t['ps_meta'], cb1_bytes=t['ps_cb1_bytes'], enable_opts=t['enable_opts'], shader_hash=t['fs_hash'])
    for s, x in zip(('vert', 'frag'), M.match_vs_ps_interface(vs, v, ps, p)): (D / f"{t['pair_id']}.{s}").write_text(x, encoding='utf-8', newline='\n')
def top_byte(text):
    """Cemu 2.6 runs the chip's unsigned shift to the right as a signed one: the top byte of a number (the alpha of the text's color) comes out as
    -1 instead of 255 (text white and thick). So the last shift only gets numbers without a sign: the same result on the console."""
    return re.sub(r'\(\((r\d+) >> 24\) & 0xFFu\)', r'(((\1 >> 23) & 0x1FEu) >> 1)', text)
def pixel(O, name):
    """Cemu 2.6 can't translate questions about the size of layered textures and cube maps (it draws nothing then), so: the layer of the
    shadow map is kept in range by the chip itself, and how many levels a cube map has comes from draw_wiiu.c, in rscale[32 + texture]."""
    text = (O / f'glsl/{name}.frag').read_text(encoding='utf-8')
    to = O / 'latte' / f'{name}.in.frag'
    text = re.sub(r'uvec4 q = uvec4\(.*uint\(tlevels(\d+)\(\)\)\);', r'uvec4 q = uvec4(0u, 0u, 1u, uint(rscale[32 + \1].x));', text)
    text = re.sub(r'float\(min\((uint\(r\d+\)), uint\(tsize\d+\(0\)\.z\) - 1u\)\)', r'float(\1)', text)
    to.write_text(text, encoding='utf-8', newline='\n')                 # tests/test_halves.py reads this one
    to = to.with_suffix('.h.frag'); to.write_text(halves.rewrite(top_byte(text if PLAIN else lean.before(text))), encoding='utf-8', newline='\n')
    return str(to)
def vertex(O, name):
    to = O / 'latte' / f'{name}.in.vert'; text = (O / f'glsl/{name}.vert').read_text(encoding='utf-8')
    to.write_text(halves.rewrite(top_byte(text if PLAIN else lean.before(text))), encoding='utf-8', newline='\n')
    return str(to)
def sunny(job):
    """The pixel program once more for places where only the sun shines (sun.py). It stays the same pair: same blocks, same textures, same input from the vertex program."""
    pair, folder, cc = job; D = Path(folder); text = (D / f'{pair}.frag').read_text(encoding='utf-8')
    if f'cb0[{sun.COUNT}][0]' not in text: return None
    vert = D / f'{pair}.vert'; to = D / f'{pair}.sun.gsh'; note = D / f'{pair}.sun.json'
    key = hashlib.md5(b''.join([text.encode(), vert.read_bytes(), Path(sun.__file__).read_bytes(), Path(cubes.__file__).read_bytes()])).hexdigest()
    if note.exists() and (old := json.loads(note.read_text())).get('key') == key and (not old['ok'] or to.exists()): return old
    r = dict(key=key, pair_id=pair, ok=False)
    try:
        t, r['block'] = sun.sun(text); f = D / f'{pair}.sun.frag'; f.write_text(t, encoding='utf-8', newline='\n'); to.unlink(missing_ok=True)
        c = subprocess.run([cc, '-vs', str(vert), '-ps', str(f), '--uniform-mode', 'block', '-v', '-o', str(to)], capture_output=True, text=True, encoding='utf-8', errors='replace', stdin=subprocess.DEVNULL, timeout=180)
        if c.returncode or not to.exists(): raise RuntimeError('not compiled: ' + (c.stdout + c.stderr)[-100:])
        b, audit = M.audit_and_patch_gsh(to.read_bytes(), disasm=c.stdout + '\n' + c.stderr, patch=True)[:2]
        if not audit['ok']: raise RuntimeError('not right for the chip')
        to.write_bytes(b); cubes.fix(str(to)); r |= dict(ok=True, gsh_path=str(to), steps=[length(D / f'{pair}.gsh'), length(to)])
    except Exception as e: r['error'] = type(e).__name__ + ': ' + str(e)[:150]
    note.write_text(json.dumps(r)); return r
def suns(good, cc, n):
    with ProcessPoolExecutor(n) as ex: S = list(ex.map(sunny, [(r['pair_id'], str(Path(r['gsh_path']).parent), cc) for r in good], chunksize=8))
    for r, s in zip(good, S):
        r.pop('sun', None)
        if s and s['ok']: r['sun'] = s
    ok = [s for s in S if s and s['ok']]
    print(sum(s is not None for s in S), 'pairs look at lamps;', len(ok), 'of them have a version for the sun alone', *([f'(steps on average {sum(s["steps"][0] for s in ok) / len(ok):.0f}, then {sum(s["steps"][1] for s in ok) / len(ok):.0f})'] if ok else []))
    for e, k in Counter(s['error'] for s in S if s and not s['ok']).most_common(5): print(f'  {k} x {e}')
def pack(O, good):
    pairs, parts, size = pak.write(good, M.pack_shader_pak_entry, O / 'shaders.pak')
    print(f'packed: {pairs} pairs of {parts} shaders, {size / 2 ** 20:.0f} MiB; registers, most: vertex {max(r["audit"]["vs_gprs"] for r in good)}, pixel {max(r["audit"]["ps_gprs"] for r in good)}')
def prepare(job):
    O, stage, name = job
    try: return (pixel if stage == 'frag' else vertex)(O, name)
    except Exception as e: return e
import more                                                     # (down here: its text is in key() for the shaders it is for, the others needn't be compiled again)
if not PLAIN: more.use(M)
def main():
    O = Path(sys.argv[1]).resolve()
    if '--pack' in sys.argv:
        good = [r for r in json.loads((O / 'latte.json').read_text()) if r['ok']]
        for r in good:                                          # (.json makes texts of numbers that are keys)
            for m in (r['vs_refl'], r['ps_refl']):
                if m.get('tex_slot_remap'): m['tex_slot_remap'] = {int(k): v for k, v in m['tex_slot_remap'].items()}
        return pack(O, good)
    cc = str(Path(sys.argv[2]).resolve()); opts = not PLAIN; test = '--texts' in sys.argv and sys.argv.index('--texts')
    P = [p for p in json.loads((O / 'pairs.json').read_text()) if p['type'] == 'G' and int(p['fs'], 16)]
    index = {tuple(l.split()[:2]): [int(x) for x in l.split()[2:4]] for a in (O / 'shaders').iterdir() if (a / 'index.txt').exists() for l in (a / 'index.txt').read_text().splitlines()}
    def const(s, h):
        off, n = index[s, h]; b = (O / 'blobs' / f'{s}_{h}.bin').read_bytes()[off:off + n]; return b + b'\0' * (-len(b) % 4)
    if test: random.seed(4); P = random.sample([p for p in P if p['vs_meta']['ok'] and p['fs_meta']['ok']], int(sys.argv[test + 1])); (O / sys.argv[test + 2]).mkdir(exist_ok=True)
    old = {} if test else {r['key']: r for r in json.loads((O / 'latte.json').read_text()) if r['ok'] and 'key' in r and Path(r['gsh_path']).exists()} if (O / 'latte.json').exists() else {}
    rules = b''.join(Path(m.__file__).read_bytes() for m in (cubes, dark, flow, halves, join, lean, share, M)) + Path(__file__).read_bytes().split(b'def pack(')[0]     # a change in how it is done: all again
    first = {}; same = {}                                       # most pairs share their text with others: each is prepared once
    texts_of = {}
    for p in P:
        for stage, meta in (('vert', 'vs_meta'), ('frag', 'fs_meta')):
            if not p[meta]['ok']: continue
            d = stage, hashlib.md5((O / f"glsl/{p['id']}.{stage}").read_bytes()).digest()
            same[p['id'], stage] = first.setdefault(d, (O, stage, p['id'])); texts_of[p['id'], stage] = d[1]
    key = lambda p: hashlib.md5(b''.join([texts_of.get((p['id'], s), b'') for s in ('vert', 'frag')] + [const('vs', p['vs']), const('fs', p['fs']), rules, str((PLAIN, '--opts' in sys.argv)).encode()] + ([Path(more.__file__).read_bytes()] if p['fs_meta']['ok'] and more.needs(p['fs_meta']) else []))).hexdigest()
    done = {p['id']: old[k] for p in P if (k := key(p)) in old}; todo = {same.get((p['id'], s)) for p in P if p['id'] not in done for s in ('vert', 'frag')}
    jobs = [j for j in first.values() if j in todo]; (O / 'latte').mkdir(exist_ok=True); n = int(os.environ.get('ZLAU_JOBS') or max(2, (os.cpu_count() or 4) * 3 // 4))
    with ProcessPoolExecutor(n) as ex: ready = dict(zip(jobs, ex.map(prepare, jobs, chunksize=8)))
    print(len(P), 'pairs,', len(done), 'of them compiled before;', len(jobs), 'different texts for the others')
    R, tasks = [], []
    for p in P:
        if p['id'] in done: R.append(done[p['id']] | dict(pair_id=p['id'])); continue
        texts = [ready.get(same.get((p['id'], stage)), 'not converted: ' + p[meta].get('error', '')) for stage, meta in (('vert', 'vs_meta'), ('frag', 'fs_meta'))]
        if wrong := [str(x) for x, ok in zip(texts, (p['vs_meta']['ok'], p['fs_meta']['ok'])) if not ok or isinstance(x, Exception)]:
            R.append(dict(pair_id=p['id'], ok=False, stage='before', error=wrong[0])); continue
        tasks.append(dict(key=key(p), compiler=cc, pair_id=p['id'], vs_hash=p['vs'], fs_hash=p['fs'], key_flags=1, vs_glsl_raw=texts[0], ps_glsl_raw=texts[1],
            vs_meta=p['vs_meta'], ps_meta=p['fs_meta'], vs_cb1_bytes=const('vs', p['vs']), ps_cb1_bytes=const('fs', p['fs']), enable_opts=opts, pair_out_dir=str(O / (sys.argv[test + 2] if test else 'latte'))))
    with ProcessPoolExecutor(n) as ex:
        if test: list(ex.map(only_texts, tasks, chunksize=4)); return
        R += list(ex.map(one, tasks, chunksize=4))
    good = [r for r in R if r['ok']]; bad = [r for r in R if not r['ok']]
    if not PLAIN: suns(good, cc, n)
    (O / 'latte.json').write_text(json.dumps(R))
    print(f'{len(good)} of {len(R)} pairs compiled for the Wii U ({"plain" if PLAIN else "with the shortcuts that change the picture" if "--opts" in sys.argv else "lean"})')
    print(sum(bool(r.get('looped')) for r in good), 'of them only with their parts in a loop;', ', '.join(f'{n} {k}' for k, n in Counter(r['asked'] for r in good if 'asked' in r).items()))
    for (s, e), n in Counter((r['stage'], r['error'][:150]) for r in bad).most_common(14): print(f'  {n:3d} x [{s}] {e}')
    if good: pack(O, good)
if __name__ == '__main__': main()
