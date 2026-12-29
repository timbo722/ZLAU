"""Cube maps (six pictures around a point) in compiled shaders (.gsh). A clause is a run of instructions of one kind, a group is what the chip does at once. The chip's CUBE instruction turns a direction into four results: two coordinates, the length of the
longest axis and which of the six sides it points at. Cemu 2.6 gets two things about it wrong, so fix(file) writes the same thing another way,
one that should mean the same on the console:
- The next instruction usually takes the results straight from the output of the last one (PV). Cemu gives the first result for all four.
  Here they go through registers instead: the ones already written, or else free ones among the four (124..127) that last for one clause,
  or else one register more than the shader had.
- The compiler rounds the number of the side. In Cemu it is kept as an integer, which rounding turns into 0. The rounding becomes a copy.
Reading registers has a limit: in each of three cycles, one register per channel. ports() finds an order that keeps to it.
fix() gives back how many cube lookups the shader has.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import itertools, struct
from pathlib import Path
CUBE, RNDNE, MOV, LITERAL, PV = 0x52, 0x13, 0x19, 253, 254
VECTOR = [(0, 1, 2), (0, 2, 1), (1, 2, 0), (1, 0, 2), (2, 0, 1), (2, 1, 0)]      # in which of the three cycles each source is read, for each order the chip has
SCALAR = [(2, 1, 0), (1, 2, 2), (2, 1, 2), (2, 2, 1)]                            # the same for the fifth (scalar) unit
ONE = {*range(0x10, 0x17), 0x18, MOV, 0x24, 0x33, *range(0x61, 0x70), 0x77, 0x78, 0x79}  # these have one source: the second is only filler
def programs(b):
    at = struct.unpack('>I', b[4:8])[0]; before = 0
    while at < len(b):
        _, head, _, _, kind, size = struct.unpack('>4sIIIII', b[at:at + 24])
        if kind in (5, 7): yield at + head, before          # the vertex and the pixel program; the part before it starts with the registers to set
        before = at + head; at += head + size
class Op:
    def __init__(s, x, y):
        s.x, s.y, s.op3 = x, y, bool(y >> 15 & 7); s.op = 0 if s.op3 else y >> 7 & 0x7FF
        s.relative = bool(x >> 9 & 1 or x >> 22 & 1 or y >> 28 & 1 or s.op3 and y >> 9 & 1)
    def sources(s): return [(s.x & 0x1FF, s.x >> 10 & 3)] + ([] if s.op in ONE else [(s.x >> 13 & 0x1FF, s.x >> 23 & 3)]) + ([(s.y & 0x1FF, s.y >> 10 & 3)] if s.op3 else [])
    def source(s, i, sel, chan):
        if i == 0: s.x = s.x & ~0xDFF | sel | chan << 10
        elif i == 1: s.x = s.x & ~(0x1FF << 13 | 3 << 23) | sel << 13 | chan << 23
        else: s.y = s.y & ~0xDFF | sel | chan << 10
    to = property(lambda s: (s.y >> 21 & 0x7F, s.y >> 29 & 3))
    writes = property(lambda s: s.op3 or bool(s.y >> 4 & 1))
    def write(s, reg): s.y = s.y & ~(0x7F << 21) | reg << 21 | 1 << 4
def clauses(b, start):
    """every clause that calculates: a list of groups, each a list of [place in the program, Op]"""
    W = lambda k: struct.unpack_from('<II', b, start + 8 * k); i, end = 0, False
    while not end:
        w0, w1 = W(i); i += 1
        if not w1 >> 29 & 1: end = bool(w1 >> 21 & 1); continue
        k, stop, groups = w0 & 0x3FFFFF, (w0 & 0x3FFFFF) + (w1 >> 18 & 0x7F) + 1, []
        while k < stop:
            group = []
            while not group or not group[-1][1].x >> 31: group.append([start + 8 * k, Op(*W(k))]); k += 1
            k += (max([0] + [c + 1 for _, o in group for s, c in o.sources() if s == LITERAL]) + 1) // 2; groups.append(group)
        yield groups
def scalar(group):
    """which of the group runs on the scalar unit: a second one for the same channel, or something only that unit can do"""
    seen, out = set(), []
    for _, o in group:
        t = o.to[1] in seen or (not o.op3 and 0x60 <= o.op <= 0x7F and o.op not in (0x70, 0x71, 0x72)) or (o.op3 and 0xC <= (o.y >> 13 & 31) <= 0xF)
        out.append(t); seen |= set() if t else {o.to[1]}
    return out
def fits(group, units, order):
    port = {}
    for (_, o), t, n in zip(group, units, order):
        S = o.sources(); fixed = sum(s >= 128 and s < PV or s >= 256 for s, _ in S)
        for i, (s, c) in enumerate(S):
            if s >= 128 or (i == 1 and S[0] == S[1] and not t): continue
            cycle = (SCALAR if t else VECTOR)[n][i]
            if t and cycle < fixed: return False           # the scalar unit reads its constants in the first cycles
            if port.setdefault((cycle, c), s) != s: return False
    return True
def ports(group):
    units = scalar(group); now = [o.y >> 18 & 7 for _, o in group]
    if all(n < (4 if t else 6) for n, t in zip(now, units)) and fits(group, units, now): return True
    for order in itertools.product(*[range(4 if t else 6) for t in units]):
        if fits(group, units, order):
            for (_, o), n in zip(group, order): o.y = o.y & ~(7 << 18) | n << 18
            return True
    return False
def free(groups, g, chan):
    """a register of this clause whose channel isn't needed any more after group g"""
    for reg in (127, 126, 125, 124):
        if any(o.writes and o.to == (reg, chan) for _, o in groups[g]): continue
        for group in groups[g + 1:]:
            if any((reg, chan) in o.sources() for _, o in group): break
            if any(o.writes and o.to == (reg, chan) for _, o in group): return reg
        else: return reg
    return None
def fix(file):
    b = bytearray(Path(file).read_bytes()); cubes = done = 0
    for start, regs in programs(b):
        more = b[regs + 3]                                 # how many registers it uses: the last byte of the first word
        faces = set()                                       # the registers that hold the number of a side now
        for groups in clauses(b, start):
            for g, group in enumerate(groups):
                for _, o in group:
                    if o.op == RNDNE and o.sources()[0] in faces: o.y = o.y & ~(0x7FF << 7) | MOV << 7; done += 1
                cube = {o.to[1]: o for _, o in group if o.op == CUBE}
                for _, o in group:
                    if o.writes: (faces.add if o.op == CUBE and o.to[1] == 3 else faces.discard)(o.to)
                if not cube: continue
                cubes += 1; after = groups[g + 1] if g + 1 < len(groups) else []
                if len(cube) != 4 or any(o.relative for _, o in group + after): raise ValueError(f'{file}: a cube lookup of another kind')
                used = {c for _, o in after for s, c in o.sources() if s == PV}
                for c in sorted(used):
                    if not cube[c].writes:
                        reg = free(groups, g, c)
                        if reg is None:
                            reg = more
                            if reg > 120: raise ValueError(f'{file}: no register free')
                            b[regs + 3] = max(b[regs + 3], reg + 1)
                        cube[c].write(reg)
                        if c == 3: faces.add(cube[c].to)
                for _, o in after:
                    for i, (s, c) in enumerate(o.sources()):
                        if s == PV: o.source(i, *cube[c].to)
                if not ports(after): raise ValueError(f'{file}: too many registers read at once')
            for group in groups:
                for at, o in group: struct.pack_into('<II', b, at, o.x, o.y)
    if cubes != done: raise ValueError(f'{file}: {cubes} cube lookups, {done} of them found')
    if done: Path(file).write_bytes(b)
    return done
