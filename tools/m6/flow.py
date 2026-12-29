"""The converted shaders go through their parts in a loop: "which part is next?", with a number (pc) that every part sets. straight() makes ordinary
if, else, for and break of that, with the same steps in the same order. Whatever isn't understood stays as it is.
How: Ramsey, "Beyond Relooper" (ICFP 2022), but with what GLSL has: a part that several ways lead to comes after all of them, and where one way
has to pass it by, a flag says so.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import re
END = 0xFFFFFFFF
class No(Exception): pass

HEAD = re.compile(r'^ *uint pc = (\d+)u;[^\n]*\n', re.M)
LOOP = re.compile(r'^ *for \(uint guard = 0u; guard < (\d+)u && pc != 0xFFFFFFFFu; guard\+\+\) \{$')
CASE = re.compile(r'^ *if \(pc == (\d+)u\) \{$')
JUMP = re.compile(r'^pc = (0xFFFFFFFF|\d+)u;$')
READ = re.compile(r'^\s*uvec4 _cbq\d+ = _cbl_\w+\(\d+u\);$')                      # a row of a table that never changes: always at the start
COND = re.compile(r'^if \((.+)\) \{ pc = (0xFFFFFFFF|\d+)u; \}$')

def number(s): return int(s, 0)
def closes(L, i):
    """the line where the block that line i opens is closed again"""
    d = 0
    for k in range(i, len(L)):
        d += L[k].count('{') - L[k].count('}')
        if d == 0: return k
    raise No('open block')

def parts(L):
    """the lines of the loop -> {number: [step, ...]}; a step: ('do', lines), ('if', condition, number) or ('go', number)"""
    out, order, i, early = {}, [], 0, []
    while i < len(L):
        if not L[i].strip(): i += 1; continue
        if READ.match(L[i]): early.append('  ' + L[i].strip()); i += 1; continue
        m = CASE.match(L[i])
        if not m: raise No('a line between the parts: ' + L[i].strip()[:40])
        n, end = int(m[1]), closes(L, i); mine = f'pc == {n}u'; steps = []
        def read(a, b):
            k = a
            while k < b:
                s = L[k].strip()
                if m := JUMP.match(s): steps.append(('go', number(m[1])))
                elif s == f'if ({mine}) {{': e = closes(L, k); read(k + 1, e); k = e
                elif m := COND.match(s):
                    c = m[1]
                    if c == mine: steps.append(('go', number(m[2])))
                    else:
                        if c.startswith(mine + ' && '): c = c[len(mine) + 4:]
                        if re.search(r'\bpc\b', c): raise No('a condition with pc')
                        steps.append(('if', c, number(m[2])))
                else:
                    e = closes(L, k) if L[k].count('{') > L[k].count('}') else k
                    for x in L[k:e + 1]:
                        if re.search(r'\b(pc|guard|ssy_n|pbk_n|pcnt_n|continue|break)\b|_ssy|_pbk|_pcnt', x): raise No('another use of pc: ' + x.strip()[:40])
                    if steps and steps[-1][0] == 'do': steps[-1][1].extend(L[k:e + 1])
                    else: steps.append(('do', L[k:e + 1]))
                    k = e
                k += 1
        read(i + 1, end)
        if n in out: raise No('a part twice')
        out[n] = steps; i = end + 1
    return out, early

def graph(P, first):
    """nodes: (lines, condition or None, next if so, next if not)"""
    N, names = [], {}
    for n in P: names[n] = len(N); N.append(None)
    names[END] = len(N); N.append(([], None, None, None))
    def to(n):
        if n not in names: raise No(f'no part {n}')
        return names[n]
    for n, steps in P.items():
        at, lines, open_ = names[n], [], True
        for s in steps:
            if not open_: break                                             # (nothing after a jump that is always taken)
            if s[0] == 'do': lines = lines + s[1]
            elif s[0] == 'go': N[at] = (lines, None, to(s[1]), None); open_ = False
            else: N.append(None); N[at] = (lines, s[1], to(s[2]), len(N) - 1); at, lines = len(N) - 1, []
        if open_: raise No('a part without an end')
    def on(x):                                                              # past parts with nothing in them
        for _ in N:
            if x is None or x == names[END] or N[x][1] is not None or any(l.strip() for l in N[x][0]): return x
            x = N[x][2]
        raise No('an empty loop')
    N = [(a, b, on(c), on(d)) for a, b, c, d in N]
    N = [(a, None, c, None) if b is not None and c == d else (a, b, c, d) for a, b, c, d in N]
    return N, on(to(first)), names[END]

def straight(text):
    try: return convert(text), None
    except No as e: return text, str(e)

def convert(text):
    h = HEAD.search(text)
    if not h: raise No('straight already')
    rest = text[h.end():].split('\n'); first = int(h[1])
    looped = LOOP.match(rest[0])
    if looped: end = closes(rest, 0); body, after = rest[1:end], rest[end + 1:]; rounds = int(looped[1])
    else:
        i = 0
        while i < len(rest) and (not rest[i].strip() or CASE.match(rest[i]) or READ.match(rest[i])): i = closes(rest, i) + 1 if CASE.match(rest[i]) else i + 1
        body, after, rounds = rest[:i], rest[i:], 128
    if any(re.search(r'\bpc\b', l) for l in after): raise No('pc after the parts')
    P, early = parts(body); N, start, stop = graph(P, first)

    succ = [[x for x in n[2:] if x is not None] for n in N]
    seen, order, stack = {start}, [], [(start, iter(succ[start]))]
    while stack:
        n, it = stack[-1]
        for s in it:
            if s not in seen: seen.add(s); stack.append((s, iter(succ[s]))); break
        else: order.append(n); stack.pop()
    order.reverse(); rank = {n: i for i, n in enumerate(order)}
    pred = {n: [] for n in order}
    for n in order:
        for s in succ[n]: pred[s].append(n)
    idom = {start: start}; moved = True
    while moved:
        moved = False
        for n in order[1:]:
            new = None
            for p in pred[n]:
                if p in idom:
                    if new is None: new = p; continue
                    a, b = p, new
                    while a != b:
                        while rank[a] > rank[b]: a = idom[a]
                        while rank[b] > rank[a]: b = idom[b]
                    new = a
            if idom.get(n) != new: idom[n] = new; moved = True
    def over(a, b):                                                         # does every way to b lead through a?
        while rank[b] > rank[a]: b = idom[b]
        return a == b
    loops = {}                                                              # the first part of a loop -> all of its parts
    for n in order:
        for s in succ[n]:
            if rank[s] <= rank[n]:
                if not over(s, n): raise No('a jump into the middle of a loop')
                inside, work = loops.setdefault(s, {s}), [n]
                while work:
                    x = work.pop()
                    if x not in inside: inside.add(x); work += pred[x]
    forward = {n: sum(1 for p in pred[n] if rank[p] < rank[n]) for n in order}
    home = lambda n: [h for h in sorted(loops, key=rank.get) if n in loops[h]]     # the loops around a part, from the outside
    follows = {n: [] for n in order}                                        # what comes after a part (or after the loop it starts), in order
    after_loop = {h: [] for h in loops}
    for n in order[1:]:
        d = idom[n]; left = [h for h in home(d) if n not in loops[h]]
        if left: after_loop[left[0]].append(n)                              # (outside of the loop: after it)
        elif forward[n] > 1: follows[d].append(n)
    flags, out = set(), list(early)

    # way: what lies around, from the outside: ('then', part): that part comes next once this is through; ('loop', first part)
    def go(frm, to, way, pad):
        """from the end of a part to another; True: whatever comes after this line in the same block isn't reached that way anyhow"""
        skipped = []
        for k in range(len(way) - 1, -1, -1):
            kind, x = way[k]
            if kind == 'then':
                if x == to:
                    for y in skipped: flags.add(y); out.append(f'{pad}skip{y} = true;')
                    return False
                skipped.append(y := x)
            else:
                if x == to: out.append(pad + 'continue;'); return True
                # out of the loop: to what follows it
                for j in range(k - 1, -1, -1):
                    if way[j][0] == 'loop': raise No('out of two loops at once')
                    if way[j][1] == to:
                        for i in range(j + 1, k): flags.add(way[i][1]); out.append(f'{pad}skip{way[i][1]} = true;')
                        out.append(pad + 'break;'); return True
                raise No('nowhere to go')
        if to == stop and not skipped: return False
        raise No('nowhere to go')
    def jump(frm, to, way, pad):
        """goes there, or puts it here if this is the only way to it"""
        if rank[to] > rank[frm] and forward[to] == 1 and not any(x == to for k, x in way if k == 'then'): return tree(to, way, pad)
        return go(frm, to, way, pad)
    def chain(n, later, way, pad, inner):
        """inner(), and after it the parts of later, each where the ways to it meet"""
        if not later: return inner(way, pad)
        y = later[-1]; first = len(out); out.append('')
        chain(n, later[:-1], way + [('then', y)], pad, inner)
        at = len(out); out.append(''); tree(y, way, pad + '  ' * (y in flags))
        if y in flags: out[first] = f'{pad}bool skip{y} = false;'; out[at] = f'{pad}if (!skip{y}) {{'; out.append(pad + '}')
        return False
    def lines(n, way, pad):
        code, cond, yes, no = N[n]
        k = min((len(l) - len(l.lstrip()) for l in code if l.strip()), default=0); out.extend(pad + l[k:] for l in code)
        if n == stop: return False
        if cond is None: return jump(n, yes, way, pad)
        at = len(out); out.append(None); a = jump(n, yes, way, pad + '  '); then = len(out) - at - 1
        if a:                                                               # it left the loop: the other way needs no else
            out[at] = f'{pad}if ({cond}) {{'; out.append(pad + '}'); return jump(n, no, way, pad)
        mid = len(out); out.append(None); jump(n, no, way, pad + '  '); other = len(out) - mid - 1
        if not other:
            del out[mid]
            if then: out[at] = f'{pad}if ({cond}) {{'; out.append(pad + '}')
            else: del out[at]
        elif not then: del out[mid]; out[at] = f'{pad}if (!({cond})) {{'; out.append(pad + '}')
        else: out[at] = f'{pad}if ({cond}) {{'; out[mid] = f'{pad}}} else {{'; out.append(pad + '}')
        return False
    def tree(n, way, pad):
        if n not in loops: return chain(n, follows[n], way, pad, lambda w, p: lines(n, w, p))
        def loop(w, p):
            out.append(f'{p}for (int guard{n} = 0; guard{n} < {rounds}; guard{n}++) {{')     # (with a sign: Cemu 2.6 doesn't know the other comparison)
            chain(n, follows[n], w + [('loop', n)], p + '  ', lambda w2, p2: lines(n, w2, p2))
            out.append(p + '}'); return False
        return chain(n, after_loop[n], way, pad, loop)
    # once through the body of a loop means: again. So the last line of it must never be reached by a way that wants out, and those all say break
    tree(start, [], '  ')
    if any(l is None for l in out): raise No('a line was left open')
    return text[:h.start()] + '\n'.join(l for l in out if l) + '\n' + '\n'.join(after)

if __name__ == '__main__':
    import sys
    t, why = straight(open(sys.argv[1], encoding='utf-8').read())
    print(why, file=sys.stderr) if why else sys.stdout.write(t)
