"""Which functions give something back in v4 to v7? By the ARM64 calling convention a result is in v0 to v3 at most, but the compiler makes
exceptions for functions that only it knows. For all others v4 to v7 needn't be written back to memory at a return.
find(m, entries) -> {function: the registers of v4 to v7 that somebody reads after it has returned}. It looks at every call in the module and
every way on from there. A function that ends by jumping to another, or that leaves these registers alone between a call and its return, passes on
what its own callers read. (v16 to v31 are never kept over a call: the few that seem to be are ways that can't be taken.)
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import re
import capstone
from capstone import arm64

_md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM); _md.detail = True
_num = {getattr(arm64, f'ARM64_REG_{p}{r}'): r for p in 'BHSDQV' for r in range(32)}
_known, DEBUG = {}, None
ALL = frozenset(range(4, 8))
sx = lambda v, b: v - (1 << b) if v >> b - 1 & 1 else v

def _rw(w):
    """-> (registers read, registers wholly written) of one vector instruction. In doubt: read"""
    if w not in _known:
        i = next(_md.disasm(w.to_bytes(4, 'little'), 0x8000000), None)
        if i is None: _known[w] = ALL, frozenset()
        else:
            a, b = i.regs_access(); R, W = {_num[x] for x in a if x in _num}, {_num[x] for x in b if x in _num}
            mn, first, ops = i.mnemonic, i.op_str.split(',')[0], [int(o) for o in re.findall(r'\b[vqdshb](\d+)\b', i.op_str)]
            if mn in ('tbl', 'fmov') and first[0] in 'vqdshb' and '[' not in first: W, R = set(ops[:1]), set(ops[1:])   # (capstone calls these read, too)
            elif mn[:2] == 'ld' and '{' in i.op_str and '}[' not in i.op_str: W, R = set(ops), set()
            elif mn in ('mov', 'ins') and '[' in first or mn in ('fmla', 'fmls', 'mla', 'mls', 'bsl', 'bit', 'bif', 'tbx') or '}[' in i.op_str or mn[-1] == '2' and mn[:3] not in ('zip', 'uzp', 'trn') or mn in ('sli', 'sri', 'sqdmlal', 'smlal', 'umlal', 'smlsl', 'umlsl', 'usra', 'ssra'):
                R |= W; W = set() if '}[' in i.op_str else W
            _known[w] = frozenset(R), frozenset(W)
    return _known[w]

def find(m, entries):
    words, lo = m.words, m.lo
    vec = lambda w: w >> 25 & 7 == 7 or w >> 25 & 5 == 4 and w >> 26 & 1
    out, on = {}, {}                                                    # on: function -> [(what it calls or jumps to, registers it doesn't touch from there to its end)]
    PTR = -1                                                            # stands for "whatever is called through a pointer"
    for a, (end, labels, tables, _) in entries.items():
        W = words[(a - lo) // 4:(end - lo) // 4]; to = on.setdefault(a, set())
        some = any(vec(w) for w in W)
        for k, w in enumerate(W):
            p, t = a + 4 * k, None
            if w >> 26 == 5: t = p + sx(w & 0x3FFFFFF, 26) * 4
            elif w >> 24 == 0x54 or w >> 25 & 63 == 26: t = p + sx(w >> 5 & 0x7FFFF, 19) * 4
            elif w >> 25 & 63 == 27: t = p + sx(w >> 5 & 0x3FFF, 14) * 4
            elif w & 0xFFFFFC1F == 0xD61F0000 and p not in tables: to.add((PTR, ALL))
            if t is not None and not a <= t < end: to.add((t, ALL))
            if w >> 26 != 37 and w & 0xFFFFFC1F != 0xD63F0000: continue
            t = p + sx(w & 0x3FFFFFF, 26) * 4 if w >> 26 == 37 else PTR
            read, back, seen, todo = out.setdefault(t, set()), set(), {}, [(p + 4, frozenset())]
            while todo:
                q, wr = todo.pop()
                while True:
                    if not a <= q < end: back |= ALL - wr; break
                    if q in seen:
                        if seen[q] <= wr: break
                        wr = seen[q] & wr
                    seen[q] = wr; x = words[(q - lo) // 4]
                    if ALL <= wr or x >> 26 == 37 or x & 0xFFFFFC1F == 0xD63F0000: break
                    if x & 0xFFFFFC1F == 0xD65F0000: back |= ALL - wr; break
                    if x & 0xFFFFFC1F == 0xD61F0000:                    # a table: any label of the function; else a jump away
                        if q in tables: todo += [(z, wr) for z in (labels if tables[q] == 'all' else tables[q])]
                        else: back |= ALL - wr
                        break
                    if x >> 26 == 5: q += sx(x & 0x3FFFFFF, 26) * 4; continue
                    if x >> 24 == 0x54 or x >> 25 & 63 == 26: todo.append((q + sx(x >> 5 & 0x7FFFF, 19) * 4, wr))
                    elif x >> 25 & 63 == 27: todo.append((q + sx(x >> 5 & 0x3FFF, 14) * 4, wr))
                    elif some and vec(x):
                        R, S = _rw(x)
                        if (R & ALL) - wr and DEBUG is not None: DEBUG.append((t, p, q, x))
                        read |= (R & ALL) - wr; wr = wr | S & ALL
                    q += 4
            if back: to.add((t, frozenset(back)))
        last = W[-1] if W else 0
        if not (last >> 26 == 5 or last & 0xFFFFFC1F in (0xD65F0000, 0xD61F0000)): to.add((end, ALL))
    again = True
    while again:
        again = False
        for a, s in list(out.items()):
            for t, regs in on.get(a, ()):
                if t == PTR: continue                                   # (what has its address taken keeps to the convention)
                o = out.setdefault(t, set())
                if not s & regs <= o: o |= s & regs; again = True
    # What is called through a pointer keeps to the convention. (One place in the game seems to read v4 to v7 after such a call, 0x9167530, but
    # also s17 to s28, which no call keeps: a way that is never taken.)
    return {a: frozenset(out[a]) for a in entries if out.get(a)}
