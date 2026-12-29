"""Branches in compiled shaders. Before a branch, one instruction asks a question and switches off every corner or pixel that doesn't take it (PRED_SET).
A clause is a run of instructions of one kind, a group is what the chip does at once. The compiler sometimes puts one more group behind that instruction in the same clause, although its result is meant for all of them, or although it throws
pixels away (KILL). The console switches off at once, so the ones that are off miss it; Cemu 2.6 only does so when the clause ends. (Real Wii U: the tall
grass stood in the wrong place and stayed black.)
fix(program, registers) keeps the answer in one register more, lets the clause go on for all, and asks for that register in a clause of its own behind it:
the same result on both. (Where the idea comes from: CREDITS.md.) It gives back the program, how many registers it needs, and in how many places this was done.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import struct
from cubes import LITERAL, Op
ALU, PUSH_BEFORE, PRED_SETNE_INT, ZERO = 8, 9, 0x45, 248
ANSWER = {0x20: 0x0C, 0x21: 0x0D, 0x22: 0x0E, 0x23: 0x0F, 0x42: 0x3A, 0x43: 0x3B, 0x44: 0x3C, 0x45: 0x3D}    # the same question, with all bits set for yes
FETCH, BRANCH = (1, 2, 3), range(4, 0x13)
def control(p):
    """the program's control flow: a list of [word, word], up to the end of the program"""
    out = []
    while not out or out[-1][1] >> 29 & 1 or not out[-1][1] >> 21 & 1: out.append(list(struct.unpack_from('<II', p, 8 * len(out))))
    return out
def groups(p, w):
    """a clause that calculates: a list of groups, each a list of (place in the program, Op)"""
    k, out = w[0] & 0x3FFFFF, []; stop = k + (w[1] >> 18 & 0x7F) + 1
    while k < stop:
        g = []
        while not g or not g[-1][1].x >> 31: g.append((k, Op(*struct.unpack_from('<II', p, 8 * k)))); k += 1
        k += (max([0] + [c + 1 for _, o in g for s, c in o.sources() if s == LITERAL]) + 1) // 2; out.append(g)
    return out
def switches(o): return not o.op3 and bool(o.y >> 2 & 1)
def places(p, cf):
    """where something comes behind the switch: number of the clause -> the switch"""
    out = {}
    for i, w in enumerate(cf):
        if not w[1] >> 29 & 1: continue
        g = groups(p, w); at = [k for k, x in enumerate(g) if any(switches(o) for _, o in x)]
        if at and at[0] != len(g) - 1: out[i] = [x for x in g[at[0]] if switches(x[1])], g[at[0] + 1:]
    return out
def fix(p, registers):
    cf = control(p); late = places(p, cf)
    if not late: return p, registers, 0
    p = bytearray(p); first = min(w[0] & 0x3FFFFF for w in cf if w[1] >> 29 & 1 or w[1] >> 23 & 0x7F in FETCH); asks = []; new, moved = [], []
    assert first >= len(cf) and registers < 123, 'late: no room'
    for i, w in enumerate(cf):
        moved.append(len(new)); new.append(w)
        if i not in late: continue
        (switch, *more), behind = late[i]; k, o = switch
        assert not more and w[1] >> 26 & 15 == PUSH_BEFORE and o.op in ANSWER and not o.y >> 3 & 1 and not o.writes, 'late: a switch of another kind'
        assert not cf[i + 1][1] >> 29 & 1 and cf[i + 1][1] >> 23 & 0x7F == 0xA, 'late: no branch behind the switch'
        assert not any(x.x >> 29 & 3 or switches(x) or any(s in (254, 255) for s, _ in x.sources()) for g in behind for _, x in g), 'late: what is behind depends on the switch'
        struct.pack_into('<I', p, 8 * k + 4, o.y & 0x601C0003 | 1 << 4 | ANSWER[o.op] << 7 | registers << 21)
        w[1] = w[1] & ~(15 << 26) | ALU << 26; asks.append((len(new), o.to[1])); new.append([0, 1 << 31 | w[1] & 1 << 30 | PUSH_BEFORE << 26])
    new += [list(struct.unpack_from('<II', p, 8 * i)) for i in range(len(cf), first)]      # (filler up to the first clause)
    if len(new) - first & 1: new.append([0, 0])                                            # clauses that read textures start at even places
    shift = len(new) - first; own = {n for n, _ in asks}; body = bytes(p[8 * first:])
    for n, w in enumerate(new[:len(cf) + len(asks)]):
        if n in own: continue
        kind = w[1] >> 23 & 0x7F
        if w[1] >> 29 & 1: w[0] = w[0] & ~0x3FFFFF | (w[0] & 0x3FFFFF) + shift
        elif kind in FETCH: w[0] = w[0] & ~0xFFFFFF | (w[0] & 0xFFFFFF) + shift
        elif kind in BRANCH:
            to = w[0] & 0xFFFFFF; assert to < len(cf) and to - 1 not in late, 'late: a branch to between'
            w[0] = w[0] & ~0xFFFFFF | moved[to]
    for n, channel in asks:
        new[n][0] = len(new) + len(body) // 8
        body += struct.pack('<II', 1 << 31 | ZERO << 13 | channel << 10 | registers, PRED_SETNE_INT << 7 | 1 << 2)
    return b''.join(struct.pack('<II', *w) for w in new) + body, registers + 1, len(asks)
