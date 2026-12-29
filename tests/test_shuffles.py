"""recompiler/shuffles.py against an ARM64 emulator: each straight piece of code with such a look-up is run twice from the same random registers and
memory, as it is and with the look-ups done as fixed moves and their loads left out. All registers and all writes must be the same at the end (but for
the registers that only held places).      test_shuffles.py <exefs of 1.0.1>
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import random, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'recompiler'))
import unicorn as uc
from unicorn import arm64_const as A
import gen, shuffles

m = gen.Module('main', sys.argv[1] + '/main', 0x8004000); ent = gen.discover_entries(m)[0]
lo, n = m.nso.rodata
def read(a, k):
    o = a - m.base
    return bytes(m.nso.image[o:o + k]) if lo <= o and o + k <= lo + n else None
def blocks(a, e):
    goes = set()
    for p in range(a, e, 4):
        w = m.word(p); k = {5: (0, 26), 0x54: (5, 19), 0x1A: (5, 19), 0x1B: (5, 14)}.get(5 if w >> 26 == 5 else 0x54 if w >> 24 == 0x54 else w >> 25 & 0x3F)
        if k and (w >> 26 == 5 or w >> 24 == 0x54 or w >> 25 & 0x3F in (0x1A, 0x1B)): goes |= {p + 4, p + gen.sext(w >> k[0] & (1 << k[1]) - 1, k[1]) * 4}
    out, cur = [], []
    for p in range(a, e, 4):
        if p in goes and cur: out.append(cur); cur = []
        cur.append(p)
    return out + [cur]
X = [getattr(A, f'UC_ARM64_REG_X{i}') for i in range(31)]; V = [getattr(A, f'UC_ARM64_REG_Q{i}') for i in range(32)]
def run(pcs, moves, loads, seed):
    r = random.Random(seed); u = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
    size = (len(m.nso.image) + 0xFFFF) & ~0xFFFF
    u.mem_map_ptr(m.base, size, uc.UC_PROT_READ | uc.UC_PROT_EXEC, IMAGE)
    u.mem_map(0x40000000, 0x100000)
    u.mem_write(0x40000000, r.randbytes(0x100000))
    writes = []
    u.hook_add(uc.UC_HOOK_MEM_WRITE, lambda u, k, a, s, v, d: writes.append((a, s, v & (1 << 8 * s) - 1)))
    for x in X: u.reg_write(x, 0x40080000 + r.randrange(0x4000) * 16)
    u.reg_write(A.UC_ARM64_REG_SP, 0x40040000)
    u.reg_write(A.UC_ARM64_REG_CPACR_EL1, 3 << 20)
    for v in V: u.reg_write(v, sum(int.from_bytes(__import__('struct').pack('<f', r.uniform(-9, 9)), 'little') << 32 * i for i in range(4)))
    skipped = set()
    for pc in pcs:
        w = m.word(pc)
        if w >> 26 in (5, 37) or w >> 24 in (0x54, 0xD6) or w >> 25 & 0x3F in (0x1A, 0x1B): break
        if pc in loads: skipped.add(loads[pc]); continue
        d = w & 31
        if pc in moves:
            old = [u.reg_read(v) for v in V]
            u.reg_write(V[d], sum((old[k >> 2] >> 32 * (k & 3) & 0xFFFFFFFF) << 32 * i for i, k in enumerate(moves[pc][2])))
            skipped.discard(d); continue
        try: u.emu_start(pc, pc + 4, count=1)
        except uc.UcError: return None
    return [u.reg_read(x) for x in X], [u.reg_read(v) for v in V], writes, skipped
import ctypes
buf = ctypes.create_string_buffer(len(m.nso.image) + 0x30000)
IMAGE = ctypes.c_void_p((ctypes.addressof(buf) + 0xFFFF) & ~0xFFFF)
ctypes.memmove(IMAGE, bytes(m.nso.image), len(m.nso.image))
done = bad = cut = shuffled = left = 0
for a in sorted(ent):
    if a in m.plt_info: continue
    bl = blocks(a, ent[a][0]); mv, ld = shuffles.find(m.word, bl, read)
    if not mv: continue
    for pcs in bl:
        if not any(p in mv for p in pcs): continue
        one, two = run(pcs, {}, {}, a), run(pcs, mv, ld, a)
        if one is None or two is None: cut += 1; continue
        done += 1; shuffled += sum(p in mv for p in pcs); left += sum(p in ld for p in pcs)
        only = [i for i in range(32) if one[1][i] != two[1][i]]
        if one[0] != two[0] or one[2] != two[2] or any(i not in two[3] or 8 <= i < 16 for i in only):
            bad += 1
            if bad < 9: print(f'{pcs[0]:#x}: other result, registers', only)
print(done, 'pieces of code,', shuffled, 'look-ups,', left, 'loads left out:', bad, 'wrong;', cut, 'could not run')
sys.exit(bad != 0 or not done)
