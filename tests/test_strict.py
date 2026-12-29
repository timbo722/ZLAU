"""The rules of the Wii U's graphics chip that Cemu forgives and the console doesn't (it stops for a second and drops the frame), for every compiled shader in shaders.pak:
registers and stack as big as declared, every declared value handed on, blocks of instructions where they may begin, only constants that were asked for.
    test_strict.py [shaders.pak]
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import struct, sys
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor
FETCH, ALU_OPS = {1, 2, 3}, {8, 9, 10, 11, 13, 14, 15}
def program(p, vertex):
    """one part -> list of broken rules, and some numbers"""
    bad = []; R = struct.unpack('>60I', p[0x20:0x110]); code = p[0x200:]; W = struct.unpack('<%dI' % (len(code) // 4), code[:len(code) // 4 * 4]); words = len(W) // 2
    gprs, stack = R[0] & 255, R[0] >> 8 & 255
    top = -1; params, positions, done, pixels = set(), set(), Counter(), set(); lowest = words; i = 0; depth = most = 0; ended = False; types = Counter(); loops = 0
    def use(r):
        nonlocal top
        if r < 124: top = max(top, r)                           # (124 to 127: only for the time of one clause)
    order = []
    while i < lowest and i < words:
        a, c = W[2 * i], W[2 * i + 1]; end = 0
        if c >> 29 & 1:
            op, at, n = c >> 26 & 15, a & 0x3FFFFF, (c >> 18 & 0x7F) + 1; lowest = min(lowest, at); types['alu'] += 1
            if op not in ALU_OPS: bad.append(f'unknown ALU clause {op}')
            if at + n > words: bad.append('ALU clause past the end'); i += 1; continue
            if op == 9: depth += 1; most = max(most, depth)
            lock = [(a >> 22 & 15, a >> 30, c >> 2 & 255), (a >> 26 & 15, c & 3, c >> 10 & 255)]
            k, e = at, at + n
            while k < e:
                lit = -1; slots = 0; chans = Counter()
                while True:
                    if k >= e: bad.append('group without an end'); break
                    x, y = W[2 * k], W[2 * k + 1]; k += 1; slots += 1; three = y >> 15 & 7
                    S = [(x & 0x1FF, x >> 10 & 3), (x >> 13 & 0x1FF, x >> 23 & 3)] + ([(y & 0x1FF, y >> 10 & 3)] if three else [])
                    for s, ch in S:
                        if s < 128: use(s)
                        elif s < 192:
                            bank, mode, addr = lock[s >= 160]
                            if not mode or (s & 31) >= 16 * min(mode, 2): bad.append(f'constant {s} without its block (mode {mode})')
                        elif s == 253: lit = max(lit, ch)
                        elif s >= 256: bad.append(f'constant register {s - 256}')
                    if y >> 21 & 0x7F != 123 if three else y >> 4 & 1: use(y >> 21 & 0x7F)      # (123: where the compiler puts what nobody wants, when it has to go somewhere)
                    chans[y >> 29 & 3] += 1
                    if x >> 31: break
                if slots > 5: bad.append(f'{slots} instructions in a group')
                if any(v > 2 for v in chans.values()): bad.append('three times the same place in a group')
                k += (lit + 2) // 2
            if k != e: bad.append('ALU clause of the wrong length')
            if op == 10: depth -= 1
            if op == 11: depth -= 2
        else:
            op, end = c >> 23 & 0x7F, c >> 21 & 1; pop = c & 7
            if op in FETCH:
                n = (c >> 10 & 7 | c >> 16 & 8) + 1; lowest = min(lowest, a); types['fetch'] += 1
                if a & 1: bad.append('fetch clause at an odd place')
                if a + 2 * n > words: bad.append('fetch clause past the end'); i += 1; continue
                for j in range(n):
                    x, y, z, _ = W[2 * (a + 2 * j):2 * (a + 2 * j) + 4]; use(x >> 16 & 0x7F); use(y & 0x7F); f = x & 31
                    if f <= 1: types['vertex fetch'] += 1
            elif op in (39, 40):
                kind, base, n, g = a >> 13 & 3, a & 0x1FFF, (c >> 17 & 15) + 1, a >> 15 & 0x7F
                if g < 124: use(g + n - 1)
                for j in range(n):
                    if kind == 2: params.add(base + j)
                    elif kind == 1: positions.add(base + j)
                    elif kind == 0: pixels.add(base + j)
                    else: bad.append('export of an unknown kind')
                if done[kind]: bad.append('export after the last one')
                if op == 40: done[kind] += 1
                order.append((kind, op))
            elif op == 11: depth += 1; most = max(most, depth)
            elif op in (4, 5, 6, 7): loops += 1; most = max(most, depth + 1) if op != 5 else most
            elif op == 14: depth -= pop
            elif op == 13: depth -= pop
            elif op not in (0, 8, 9, 10, 12, 15, 16, 19, 20): bad.append(f'unknown CF instruction {op}')
            if op in (10, 13, 15, 4, 5, 6, 7, 8, 9) and a > words: bad.append('jump past the end')
        i += 1
        if end: ended = True; break
    if not ended: bad.append('no end')
    if top >= gprs: bad.append(f'register {top} used, {gprs} declared')
    if most > stack * 4 and most: bad.append(f'{most} levels of ifs, stack for {stack * 4}')
    if most and not stack: bad.append('ifs without a stack')
    if vertex:
        n = (R[2] >> 1 & 31) + 1
        if params != set(range(n)): bad.append(f'hands on {sorted(params)}, declared {n}')
        if 60 not in positions: bad.append('no position')
        if done[1] != 1 or done[2] != 1: bad.append(f'last exports: position {done[1]}, values {done[2]}')
    else:
        n = R[2] & 63
        if n > gprs: bad.append(f'{n} inputs, {gprs} registers')
        if not n and not R[2] >> 28 & 1: bad.append('no input, and nothing to say which pixels')     # (none is fine, as long as the chip works out positions)
        if R[4] != n: bad.append(f'{n} inputs, {R[4]} described')
        if done[0] != 1: bad.append(f'last exports: {done[0]}')
        if (R[1] >> 1 & 15) != len([x for x in pixels if x < 8]): bad.append(f'colors {sorted(pixels)}, declared {R[1] >> 1 & 15}')
    return bad, dict(gprs=gprs, stack=stack, most=most, size=len(code), loops=loops, order=tuple(order))
def job(x): return x[0], program(x[1], x[2])
def load(file):
    b = open(file, 'rb').read(); _, _, n, size, np, la, _, _ = struct.unpack('>4s7I', b[:32]); V, P, pairs = set(), set(), []
    for i in range(n):
        v, p, vs, ps = struct.unpack_from('>2Q2I', b, 32 + size * i); V.add(vs); P.add(ps); pairs.append((v, p, vs, ps))
    part = lambda k: (lambda at, n: b[at:at + n])(*struct.unpack_from('>2I', b, la + 8 * k))
    return part, V, P, pairs
def main():
    part, V, P, pairs = load(sys.argv[1] if len(sys.argv) > 1 else 'build/m6/shaders.pak'); kinds, first, users = Counter(), {}, defaultdict(int); info = {}
    for _, _, v, p in pairs: users[v] += 1; users[p] += 1
    with ProcessPoolExecutor(6) as ex:
        for k, (bad, more) in ex.map(job, [(k, part(k), k in V) for k in sorted(V | P)], chunksize=64):
            info[k] = more
            for x in set(bad):
                y = ('vertex: ' if k in V else 'pixel: ') + x; kinds[y] += 1; first.setdefault(y, k)
    print(len(V), 'vertex and', len(P), 'pixel shaders')
    for y, n in kinds.most_common(40): print(f'{n:6} {y}   (first: part {first[y]})')
    for name, K in (('vertex', V), ('pixel', P)):
        print(name, {w: max(info[k][w] for k in K) for w in ('gprs', 'stack', 'most', 'size', 'loops')}, 'orders of exports:', Counter(info[k]['order'] for k in K).most_common(6))
    # a pixel shader may only ask for values the vertex shader hands on
    lost = Counter()
    for v, p, vs, ps in pairs:
        A, B = part(vs), part(ps); R = struct.unpack('>60I', A[0x20:0x110]); S = struct.unpack('>58I', B[0x20:0x108]); n = (R[2] >> 1 & 31) + 1
        ids = [R[4 + j // 4] >> 8 * (j % 4) & 255 for j in range(n)]
        for x in S[5:5 + S[4]]:
            if x & 255 not in ids: lost[x & 255] += 1
    print('values asked for that nobody hands on, by number:', {hex(k): n for k, n in lost.most_common(8)}, 'of', len(pairs), 'pairs')
    return bool(kinds)
if __name__ == '__main__': sys.exit(main())
