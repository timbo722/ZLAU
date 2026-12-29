"""M6: every shader pair in the game's files, in the form that convert.py reads.    all_shaders.py <romfs> <exefs> <build/m6>
Writes shaders/all/ (pairs.txt, index.txt, one file per shader) for convert.py. Three libraries are in the program itself (main). The shaders are the game's own: they stay in build/, which git ignores.
Vertex inputs arrive as floats, except the numbers of bones, which are whole: the files give every input a name, and theirs is a_Index or i_Index0, i_Index1.
(aVertexIndex in the menus' shaders is a place on the screen, whatever its name says.)
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import shutil, struct, sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
from shader_files import fnv, u32, u64
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'recompiler')); import nso
WHOLE = 0x27                                                    # any of the NVNformats convert.py knows as unsigned whole numbers
def text(l, p): return bytes(l[p + 2:p + 2 + struct.unpack_from('<H', l, p)[0]]).decode()
def inputs(l, prog):                                            # {place: name}, from the program's description
    r = u64(l, prog + 0x78); s = u64(l, r) if r else 0
    if not s: return {}
    d, slots = struct.unpack_from('<Q', l, s)[0], u64(l, s + 0x38); n = u32(l, d + 4)
    return {struct.unpack_from('<i', l, slots + 4 * i)[0]: text(l, u64(l, d + 8 + 16 * (i + 1) + 8)) for i in range(n)}
def group(l, prog): return struct.unpack_from('<3I', l, u64(l, u64(l, prog + 0x78) + 40) + 64)      # a compute program's group size
def one(f):
    b, at, pairs, blobs, memo = bytes(nso.Nso(str(f)).image) if f.name == 'main' else f.read_bytes(), 0, {}, {}, {}
    while (at := b.find(b'BNSH\0\0\0\0', at)) >= 0:              # (a library can be inside of another file)
        size = u32(b, at + 0x1C); l = b[at:at + size]; at += 8
        if len(l) != size or l[0x60:0x64] != b'grsc': continue
        for v in range(u32(l, 0x7C)):
            for w in range(3):
                prog = u64(l, u64(l, 0x80) + 64 * v + 8 * w)
                if not prog: continue
                got = {}
                for stage in range(1, 7):
                    s = u64(l, prog + 8 * stage)
                    if not s or not u64(l, s + 16): continue
                    control, code = u64(l, s + 8), u64(l, s + 16); a, n = u32(l, control + 0x700), u32(l, control + 0x6FC)
                    k = at, code, a, n
                    if k not in memo: d = l[code:code + a + n]; memo[k] = fnv(d); blobs[stage, memo[k]] = a, n, d
                    got[stage] = memo[k]
                if set(got) == {1, 5}: pairs.setdefault((got[1], got[5]), set()).add(tuple(sorted(p for p, name in inputs(l, prog).items() if name.startswith(('a_Index', 'i_Index')))))
                elif set(got) == {6}: pairs.setdefault((got[6], 0), set()).add(group(l, prog))
                else: raise ValueError(f'{f}: a program with stages {set(got)}')
    return pairs, blobs
if __name__ == '__main__':
    romfs, out = Path(sys.argv[1]), Path(sys.argv[3]) / 'shaders/all'
    shutil.rmtree(out, ignore_errors=True); out.mkdir(parents=True)
    files = sorted((f for f in romfs.rglob('*') if f.suffix in ('.bfsha', '.ptcl', '.arc')), key=lambda f: -f.stat().st_size)
    files.insert(0, Path(sys.argv[2]) / 'main'); pairs, blobs = {}, {}
    with ProcessPoolExecutor() as ex:
        for p, b in ex.map(one, files):
            blobs.update(b)
            for k, v in p.items(): pairs.setdefault(k, set()).update(v)
    twice = [k for k, v in pairs.items() if len(v - {()}) > 1]; assert not twice, twice
    index, lines = [], []
    for (stage, h), (a, n, d) in sorted(blobs.items()):
        s = {1: 'vs', 5: 'fs', 6: 'cs'}[stage]
        index.append(f'{s} {h:016x} {a} {n} ' + ('%d %d %d' % next(iter(pairs[h, 0])) if stage == 6 else '0 0 0')); (out / f'{s}_{h:016x}.bin').write_bytes(d)
    for (v, f), whole in sorted(pairs.items()):
        if not f: lines.append(f'C {v:016x} {f:016x} 1 a r'); continue
        places = max(whole, key=len); lines.append(f'G {v:016x} {f:016x} 1 a' + ','.join(str(WHOLE if i in places else 0) for i in range(16)) + ' r1,53')
    (out / 'index.txt').write_text('\n'.join(index) + '\n', newline='\n'); (out / 'pairs.txt').write_text('\n'.join(lines) + '\n', newline='\n')
    print(len(lines), 'pairs,', len(index), 'shaders,', sum(max(map(len, w)) > 0 for (_, f), w in pairs.items() if f), 'with bone numbers')
