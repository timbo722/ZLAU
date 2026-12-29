"""late.py on every program of a shaders.pak that was packed without it: each must come out the same but for what it is meant to change.
    test_late.py old.pak [new.pak]        (new.pak: must hold exactly what late.py makes of old.pak)
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import struct, sys
from collections import Counter
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools/m6'))
import late
PROGRAM = 0x200
def read(f):
    b = Path(f).read_bytes(); _, _, pairs, size, parts, at, _, _ = struct.unpack_from('>4s7I', b)
    rows = [b[32 + k * size:32 + (k + 1) * size] for k in range(pairs)]
    return rows, [b[a:a + n] for a, n in (struct.unpack_from('>2I', b, at + 8 * k) for k in range(parts))]
def listing(p):
    """the program without any addresses: what is done, in order, and where each branch goes (as a number that inserted clauses don't change)"""
    cf = late.control(p); number, n = [], 0
    for i, w in enumerate(cf):
        number.append(n); own = w[1] >> 29 & 1 and w[1] >> 26 & 15 == late.PUSH_BEFORE and not w[1] >> 18 & 0x7F and i and cf[i - 1][1] >> 29 & 1 and late.groups(p, w)[0][0][1].op == late.PRED_SETNE_INT
        n += not own
    out = []
    for w in cf:
        kind = w[1] >> 23 & 0x7F
        if w[1] >> 29 & 1: a = w[0] & 0x3FFFFF; out.append(['alu', w[0] >> 22, w[1], p[8 * a:8 * (a + (w[1] >> 18 & 0x7F) + 1)]])
        elif kind in late.FETCH: a = w[0] & 0xFFFFFF; n = (w[1] >> 10 & 7 | w[1] >> 16 & 8) + 1; assert not a & 1; out.append(['fetch', w[0] >> 24, w[1], p[8 * a:8 * a + 16 * n]])
        elif kind in late.BRANCH: out.append(['branch', number[w[0] & 0xFFFFFF], w[1], b''])
        else: out.append(['other', w[0], w[1], b''])
    return out
def check(old, new, had, has):
    a, b = listing(old), listing(new); where = late.places(old, late.control(old)); assert not late.places(new, late.control(new)), 'still late'
    assert has == had + 1; k = 0
    for i, x in enumerate(a):
        y = b[k]; k += 1
        if i not in where: assert x == y, ('clause', i); continue
        assert x[2] >> 26 & 15 == 9 and y[2] >> 26 & 15 == 8 and (x[2] ^ y[2]) & ~(15 << 26) == 0 and x[1] == y[1]
        ((place, o),), _ = where[i]; at = 8 * (place - (late.control(old)[i][0] & 0x3FFFFF)); p, q = x[3], y[3]
        assert p[:at + 4] == q[:at + 4] and p[at + 8:] == q[at + 8:], 'more than the switch changed'
        z = late.Op(*struct.unpack('<II', q[at:at + 8])); assert z.op == late.ANSWER[o.op] and z.writes and z.to == (had, o.to[1]) and z.y & 0x1C0003 == o.y & 0x1C0003 and not z.y & 0x8000006C
        ask = b[k]; k += 1; assert ask[2] >> 26 & 15 == 9 and len(ask[3]) == 8 and ask[2] >> 30 & 1 == x[2] >> 30 & 1
        q = late.Op(*struct.unpack('<II', ask[3])); assert q.op == late.PRED_SETNE_INT and q.y >> 2 & 3 == 1 and not q.writes and q.sources() == [(had, o.to[1]), (late.ZERO, 0)]
    assert k == len(b)
def main():
    rows, parts = read(sys.argv[1]); n = Counter(); most = [0, 0]
    made = []
    for x in parts:
        r = struct.unpack_from('>I', x, 0x20)[0]; vertex = struct.unpack_from('>I', x, 0x20 + 0xD0)[0] == len(x) - PROGRAM
        p, g, k = late.fix(x[PROGRAM:], r & 0xFF); n['programs'] += 1
        if k: check(x[PROGRAM:], p, r & 0xFF, g); n['changed'] += 1; n['places'] += k; most[not vertex] = max(most[not vertex], g)
        else: assert p == x[PROGRAM:] and g == r & 0xFF
        made.append((g, p))
    print(dict(n), 'most registers in a changed one: vertex %d, pixel %d' % tuple(most))
    if len(sys.argv) > 2:
        rows2, parts2 = read(sys.argv[2]); assert len(rows) == len(rows2)
        for a, b in zip(rows, rows2):
            assert a[:16] == b[:16] and a[24:] == b[24:]
            for k in (0, 1):
                i, j = struct.unpack_from('>I', a, 16 + 4 * k)[0], struct.unpack_from('>I', b, 16 + 4 * k)[0]
                if i < len(made): assert made[i] == (parts2[j][0x23], parts2[j][PROGRAM:]), (i, j)
        print('the new file holds exactly that,', len(rows2), 'pairs')
    print('ok')
if __name__ == '__main__': main()
