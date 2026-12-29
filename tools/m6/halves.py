"""The Switch's chip keeps two half-size numbers in one register for free. The Wii U's has no instruction for that: the compiler spells out
every packing and unpacking in dozens of steps. So here each half gets a variable of its own (r5l, r5h) and nothing is packed any more, except
where the bits of the whole register are really needed.
A half is only taken from its variable where every way through the shader that leads there has filled it (known), and a register is only left
unpacked where no way onwards reads its bits (needed). Jumps this file doesn't understand stop it with an error. One way out is left aside:
a loop that has gone round 100000 times is stopped halfway, and then the colour is meaningless anyway. Tested by tests/test_halves.py.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import re, struct

REG = re.compile(r'\br(\d+)\b')
SET = re.compile(r'^\s*r(\d+) = (.*);\s*$')                     # a line that always sets a register
SOME = re.compile(r'\br(\d+)\s*=(?!=)')
PACK = re.compile(r'^(\s*)r(\d+) = hpack\((.*), ([0-3])u, r(\d+)\);\s*$')
HX = re.compile(r'\bhx\(((?:r\d+|0x[0-9a-fA-F]+u|\d+u|cb\d+\[[^\[\]]*\]\[[^\[\]]*\])), ([0-3])u\)')
ODD = re.compile(r'\br\d+\s*(?:[-+|&^*/%]|<<|>>)=|\br\d+(?:\+\+|--)|(?:\+\+|--)r\d+\b|MulExtended\(.*r\d+\)|mulExtended\(.*r\d+\)')

def ways(L):
    """For each line, which lines can come after it (rather too many than too few)."""
    n = len(L); end = n; stack = []; close = {}
    for i, l in enumerate(L):                                   # which line closes the brace that a line leaves open
        s = l.split('//')[0]; low = 0; d = 0
        for c in s:
            if c == '{': d += 1
            elif c == '}': d -= 1; low = min(low, d)
        for _ in range(-low): close[stack.pop()] = i
        for _ in range(d - low): stack.append(i)
    assert not stack, 'braces'
    case = {}; ssy = set(); pbk = set(); switch = None; done = None; start = None
    for i, l in enumerate(L):
        if m := re.match(r'\s*case (\d+)u:', l): case[int(m[1])] = i
        for m in re.finditer(r'\bssy\[ssy_n\+\+\] = (\d+)u;', l): ssy.add(int(m[1]))
        for m in re.finditer(r'\bpbk\[pbk_n\+\+\] = (\d+)u;', l): pbk.add(int(m[1]))
        if m := re.search(r'\buint pc = (\d+)u;', l): start = int(m[1])
        if 'switch (pc)' in l: assert switch is None, 'two switches'; switch = i
        if '} while (false);' in l: assert done is None, 'two do blocks'; done = i
        if 'if (exit_now) break;' in l: done = i
    loops = [i for i, l in enumerate(L) if re.search(r'\bfor \(|\bwhile \(|\bdo \{', l) and not re.search(r'lmem\[|while \(false\)', l)]
    assert len(loops) <= 1, 'loops'
    after_loop = close[loops[0]] if loops else None
    out = []
    for i, l in enumerate(L):
        s = l.strip(); to = {i + 1}
        jump = re.search(r'\bpc = ([^;]*); continue;', s)
        if jump:
            t = jump[1]
            if t == 'ssy[--ssy_n]': k = ssy
            elif t == 'pbk[--pbk_n]': k = pbk
            elif t == 't': k = set(case)                         # through a table in the constants: anywhere there is a label
            else: k = {int(re.fullmatch(r'(\d+)u', t)[1])}
            alone = s.startswith('pc =')
            to = {case[x] for x in k} | (set() if alone else {i + 1})
        elif 'continue' in s: raise ValueError('continue: ' + s)
        elif s.startswith('exit_now = true; break;') or s == 'break;': to = {done, after_loop if after_loop is not None else done}
        elif 'if (exit_now) break;' in s: to = {i + 1, after_loop}
        elif s.startswith('default: exit_now = true; break;'): to = {done}
        elif s.startswith('discard;') or s.startswith('return;'): to = set() if s.startswith('discard;') else {end}
        elif re.search(r'\bbreak\b', s): raise ValueError('break: ' + s)
        if i == switch: to = {case[start]}                      # the first time; later rounds come through the jumps above
        if i in close and re.search(r'\b(if|else)\b', s): to.add(close[i]); to.add(close[i] + 1)
        if loops and i == after_loop: to.add(loops[0])
        out.append(sorted(x for x in to if x is not None and x <= n))
    return out

def number(v):
    """A half-size constant, written as an ordinary one."""
    x = struct.unpack('<e', struct.pack('<H', v))[0]
    return f'uintBitsToFloat(0x{struct.unpack("<I", struct.pack("<f", x))[0]:08x}u)'

def rewrite(text):
    # The chip's packing gives a negative number's sign to the upper half as well: without the mask it wrote over what was there (white lines on the fountain's walls)
    text = text.replace('uint lo = packHalf2x16(vec2(r.x, 0.0f)),', 'uint lo = packHalf2x16(vec2(r.x, 0.0f)) & 0xFFFFu,')
    if ' = hpack(' not in text: return text
    a = text.index('void main() {'); a = text.index('\n', a) + 1
    head, L = text[:a], text[a:].split('\n')
    last = max(i for i, l in enumerate(L) if l.startswith('}')); tail = L[last:]; L = L[:last]
    for l in L:
        if ODD.search(l): raise ValueError('a register changed in an unusual way: ' + l)
    first = {}
    for i, l in enumerate(L):
        if m := re.match(r'\s*uint r(\d+) = 0u;\s*$', l): first[int(m[1])] = i
    P = [PACK.match(l) for l in L]
    for l, p in zip(L, P):
        if p: assert p[2] == p[5], l
        elif 'hx(' in l or 'hpack(' in l: raise ValueError('packed numbers in an unusual place: ' + l)
    to = ways(L); n = len(L); N = max(first) + 1; ALL = (1 << 2 * N) - 1       # bit 2r: lower half of r, 2r + 1: upper half
    lo, hi = (lambda r: 1 << 2 * r), (lambda r: 2 << 2 * r)
    # known: forwards, on every way
    known = [None] * (n + 1); known[0] = 0; work = [0]
    while work:
        i = work.pop()
        if i >= n: continue
        k = known[i]; p = P[i]
        if p:
            r, m = int(p[2]), int(p[4]); k = {0: k | lo(r) | hi(r), 1: k & ~(lo(r) | hi(r)), 2: k | lo(r), 3: k | hi(r)}[m]
        elif (m := re.match(r'\s*uint r(\d+) = 0u;\s*$', L[i])): k |= lo(int(m[1])) | hi(int(m[1]))
        else:
            for m in SOME.finditer(L[i]): k &= ~(lo(int(m[1])) | hi(int(m[1])))
        for j in to[i]:
            new = k if known[j] is None else known[j] & k
            if new != known[j]: known[j] = new; work.append(j)
    # what each line reads: bits of whole registers, and halves from their variables
    bits, soft = [0] * n, [0] * n; expr = [None] * n
    def part(i, lane):
        """The calculation of one half, with ordinary numbers."""
        def one(m):
            v, k = m[1], int(m[2]); up = lane if k == 0 else k == 3
            if v[0] == 'r':
                r = int(v[1:])
                if k == 1: bits[i] |= lo(r) | hi(r); return f'as_f({v})'
                b = hi(r) if up else lo(r)
                if known[i] & b: soft[i] |= b; return v + ('h' if up else 'l')
                bits[i] |= b
            elif v[0] != 'c':
                x = int(v.rstrip('u'), 0)
                return f'uintBitsToFloat(0x{x:08x}u)' if k == 1 else number(x >> 16 if up else x & 0xFFFF)
            elif k == 1: return f'as_f({v})'
            return f'unpackHalf2x16({v}).{"y" if up else "x"}'
        e = HX.sub(one, P[i][3]); assert 'hx(' not in e, e
        return e
    for i, l in enumerate(L):
        if known[i] is None: continue                           # no way leads here
        if P[i]:
            m = int(P[i][4]); expr[i] = [part(i, 0) if m != 3 else None, part(i, 1) if m in (0, 3) else None]
        else:
            m = SET.match(l); s = m[2] if m else l
            if re.match(r'\s*uint r\d+ = 0u;', l): continue
            for x in REG.finditer(s): bits[i] |= lo(int(x[1])) | hi(int(x[1]))
    # needed: backwards, on any way
    back = [[] for _ in range(n + 1)]
    for i in range(n):
        for j in to[i]: back[j].append(i)
    nb, ns = [0] * (n + 1), [0] * (n + 1); ob, os_ = [0] * n, [0] * n; work = list(range(n)); inq = [True] * n
    def step(i):
        b = s = 0
        for j in to[i]: b |= nb[j]; s |= ns[j]
        ob[i], os_[i] = b, s
        p = P[i]
        if p:
            r, m = int(p[2]), int(p[4]); w = {0: lo(r) | hi(r), 1: lo(r) | hi(r), 2: lo(r), 3: hi(r)}[m]
            b &= ~w; s &= ~w
        elif (m := SET.match(L[i]) or re.match(r'\s*uint r(\d+) = 0u;', L[i])): w = lo(int(m[1])) | hi(int(m[1])); b &= ~w; s &= ~w
        return b | bits[i], s | soft[i]
    while work:
        i = work.pop(); inq[i] = False; b, s = step(i)
        if (b, s) != (nb[i], ns[i]):
            nb[i], ns[i] = b, s
            for j in back[i]:
                if not inq[j]: inq[j] = True; work.append(j)
    for i in range(n): step(i)
    # the new text
    out, used = [], set(); packs = 0
    for i, l in enumerate(L):
        p = P[i]
        if not p or known[i] is None: out.append(l if not p else ''); continue
        d, r, m = p[1], int(p[2]), int(p[4])
        if m == 1: out.append(f'{d}r{r} = as_u({expr[i][0]});'); continue
        line = []; names = []
        both = m == 0
        for lane, e in enumerate(expr[i]):
            if e is None: continue
            b = hi(r) if lane else lo(r); v = f'r{r}' + 'lh'[lane]
            if (os_[i] | ob[i]) & b: line.append((f'float n{lane} = ' if both else f'{v} = ') + f'hf({e});'); names.append((lane, v, b)); used.add(v)
        if both and names: line = ['{ ' + ' '.join(line)] + [f'{v} = n{lane};' for lane, v, b in names]
        for lane, v, b in names:
            if ob[i] & b:
                packs += 1
                line.append(f'r{r} = (r{r} & 0x0000FFFFu) | (packHalf2x16(vec2({v}, 0.0f)) << 16);' if lane else f'r{r} = (r{r} & 0xFFFF0000u) | (packHalf2x16(vec2({v}, 0.0f)) & 0xFFFFu);')
        if both and names: line.append('}')
        out.append(d + ' '.join(line))
    for i in range(n):
        for r in first:
            for b, v in ((lo(r), f'r{r}l'), (hi(r), f'r{r}h')):
                if soft[i] & b: used.add(v)
    names = sorted(used, key=lambda v: (int(v[1:-1]), v[-1]))
    decl = ['  float ' + ', '.join(f'{v} = 0.0f' for v in names[i:i + 8]) + ';' for i in range(0, len(names), 8)]
    rewrite.packs = packs
    return head.replace('void main() {', 'float hf(float x) { return x; }\nvoid main() {') + '\n'.join(decl + out + tail)
