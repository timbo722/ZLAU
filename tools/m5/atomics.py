"""After gen.py: count up or down by one in a single step.   atomics.py <build/m5/gen> <exefs>
The game counts who uses an object with a loop of four instructions: read a 64-bit number and watch it, add or take away one, write it if nobody
else did, and again if someone did. In C that was two calls and a loop, 80,000 times over. Here each becomes one call (rc64, g_rc64 in
runtime/core/cpu_atomics.c). The few places that ask for order while counting up (ldaxr) keep their loop: <exefs> tells which. Changes the files in place; a second run finds nothing left to do.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import re, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import struct
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'recompiler'))
from nso import Nso  # noqa: E402

def in_order(exefs):
    """Labels of the loops that add one to a 64-bit number and ask for order: ldaxr x, add 1, stlxr"""
    found = set()
    for name, base in (('main', 0x8004000), ('subsdk0', 0x9cde000), ('subsdk1', 0xa622000), ('sdk', 0xad37000)):
        im = bytes(Nso(f'{exefs}/{name}').image)
        for m in re.finditer(rb'[\x00-\xff][\xfc-\xff]\x5f\xc8', im):
            if m.start() % 4 or m.start() + 8 > len(im): continue
            if struct.unpack_from('<I', im, m.start() + 4)[0] & 0xfffffc00 == 0x91000400: found.add(f'L_{base + m.start():x}')
    return found
STRICT = set()

X = r'(c->x\[\d+\]|_[xw]\d+)'
READ = r'(L_[0-9a-f]+):;\n\s*' + X + r' = \(uint64_t\)\(ldx64\(c, ' + X + r'\)\);\n\s*'
WRITE = r'\n\s*\{ uint32_t st = stx64\(c, ' + X + ', ' + X + r'\); ' + X + r' = \(uint32_t\)\(st\); \}\n\s*if \(\(uint32_t\)' + X + r' != 0\) \{ __asm__ volatile\([^;]*\); goto (L_[0-9a-f]+); \}\n'
FAST = re.compile(READ + X + r' = \(uint64_t\)\(' + X + r' ([+-]) 0x1ull\);' + WRITE)
SMALL = re.compile(READ + r'g_addi64\(c, (0x[0-9a-f]+)u\);' + WRITE)
reg = lambda x: int(re.search(r'\d+', x)[0])
def one(f):
    t = f.read_text(encoding='utf-8'); n = 0
    labels = {}
    for k in re.findall(r'\bL_[0-9a-f]+\b', t): labels[k] = labels.get(k, 0) + 1
    def label(k): return '' if labels[k] == 2 else k + ':;\n'      # (only its own loop went there)
    def fast(m):
        nonlocal n
        at, old, base, new, a, op, base2, new2, status, s2, to = m.groups()
        if at in STRICT and op == '+': return m[0]
        if not (at == to and old == a and base == base2 and new == new2 and status == s2): return m[0]
        if len({old, status, base}) < 3 or new in (status, base): return m[0]
        n += 1
        return f'{label(at)}    {{ uint64_t o_ = rc64(c->mem, (uint32_t){base}, {op}1); {old} = o_; {new} = (uint64_t)(o_ {op} 0x1ull); {status} = 0u; }}\n'
    def small(m):
        nonlocal n
        at, old, base, d, base2, new2, status, s2, to = m.groups(); d = int(d, 16); rd, rn, sub, imm = d & 31, d >> 5 & 31, d >> 10 & 1, d >> 11
        if at in STRICT and not sub: return m[0]
        if not (at == to and rn == reg(old) and rd == reg(new2) and base == base2 and status == s2 and imm == 2): return m[0]     # (imm: 1, not shifted)
        r = reg(base), reg(old), rd, reg(status)
        if len({r[0], r[1], r[3]}) < 3 or rd in (r[0], r[3]) or 31 in r: return m[0]
        n += 1
        return f'{label(at)}    g_rc64(c, {r[0] | r[1] << 5 | rd << 10 | r[3] << 15 | sub << 20:#x}u);\n'
    u = SMALL.sub(small, FAST.sub(fast, t))
    if n: f.write_text(u, encoding='utf-8', newline='\n')
    return n, len(re.findall(r'(?<![a-z_])stx64\(', u))
if __name__ == '__main__':
    STRICT |= in_order(sys.argv[2])
    with ThreadPoolExecutor(8) as ex: r = list(ex.map(one, sorted(Path(sys.argv[1]).glob('*/*.c'))))
    print(f'counting: {sum(a for a, _ in r)} loops are one call now, {sum(b for _, b in r)} others left as they were')
