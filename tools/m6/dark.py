"""A lamp that gives a spot no light is left as soon as that is certain.
A program for light goes through the lamps of its tile. For a bulb or a cone it works out how far the light reaches and how the surface is turned, and then a lot more: how much shines back, in which colours. All
of that is multiplied by the first two and added up. Where one of them is 0 (out of reach, outside the cone, turned away), 0 is added. So: first only what is needed to know that number, and the rest only if it
isn't 0. The statements stay the same, only their order changes, and names that were used several times get a number.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import re
REG = r'\b(r\d+[lh]?)\b'
DEF = re.compile(r'\s*(r\d+[lh]?) = (.*);$')
class No(Exception): pass
def split(s):
    """arguments of a call, or factors at the outermost level"""
    out, depth, at = [], 0, 0
    for i, c in enumerate(s):
        if c in '([': depth += 1
        elif c in ')]': depth -= 1
        elif depth == 0 and (c == ',' or s.startswith(' * ', i)): out.append(s[at:i].strip()); at = i + (1 if c == ',' else 3)
    return out + [s[at:].strip()]
def bare(s):
    s = s.strip()
    while s.startswith('('):
        depth = 0
        for i, c in enumerate(s):
            depth += (c == '(') - (c == ')')
            if not depth: break
        if i < len(s) - 1: return s
        s = s[1:-1].strip()
    return s
def zero(e, Z):
    """is this certainly 0 (or -0) when the names in Z are?"""
    e = bare(e)
    if e in Z: return True
    if e.startswith('-'): return zero(e[1:], Z)
    m = re.match(r'(as_f|as_u|hf|saturate|fma)\((.*)\)$', e)
    if m and bare('(' + m[2] + ')') is not None and closes(e): 
        a = split(m[2])
        if m[1] == 'fma': return len(a) == 3 and (zero(a[0], Z) or zero(a[1], Z)) and zero(a[2], Z)
        return len(a) == 1 and zero(a[0], Z)
    f = split(e)
    return len(f) > 1 and any(zero(x, Z) for x in f)
def closes(e):
    i = e.index('('); depth = 0
    for k in range(i, len(e)):
        depth += (e[k] == '(') - (e[k] == ')')
        if not depth: return k == len(e) - 1
def block(B, pad):
    """the statements of one kind of lamp -> the same with the question in between"""
    now = {}; S = []                                            # name -> its latest number; (name, text, names it reads)
    for l in B:
        if not l.strip(): continue
        m = DEF.match(l)
        if not m or ';' in m[2]: raise No('not only sums')
        e = re.sub(REG, lambda x: now.get(x[1], x[1]), m[2])
        base = m[1]; name = f'{base}_{len(S)}'; now[base] = name; S.append((name, e, set(re.findall(r'\br\d+[lh]?(?:_\d+)?\b', e)), base))
    # the sums over all lamps: x = fma(a, b, x) with the x from before
    sums = [(i, s) for i, s in enumerate(S) if now[s[3]] == s[0] and re.search(r', as_f\(' + s[3] + r'\)\)\)$', s[1])]
    if len(sums) < 3: raise No('no sums')
    def dark(k):
        Z = {S[k][0]}
        for n, e, _, _ in S[k + 1:]:
            if zero(e, Z): Z.add(n)
        return all((lambda a: zero(a[0], Z) or zero(a[1], Z))(split(re.match(r'as_u\(fma\((.*)\)\)$', s[1])[1])) for _, s in sums)
    where = {s[0]: i for i, s in enumerate(S)}
    def needs(k):
        todo, got = [k], set()
        while todo:
            i = todo.pop()
            if i not in got: got.add(i); todo += [where[n] for n in S[i][2] if n in where]
        return got
    best = next((k for k in reversed(range(len(S))) if S[k][3] not in {x[3] for _, x in sums} and dark(k)), None)      # the last one that everything is multiplied by: it holds all the reasons at once
    if best is None: raise No('nothing decides')
    first = needs(best); decl = lambda i: ('float ' if S[i][3][-1] in 'lh' else 'uint ') + f'{S[i][0]} = {S[i][1]};'
    v = S[best][0]; ask = f'{v} != 0.0f' if S[best][3][-1] in 'lh' else f'as_f({v}) != 0.0f'; sum_ = {i for i, _ in sums}
    out = [pad + decl(i) for i in sorted(first)] + [pad + f'if ({ask}) {{'] + [pad + '  ' + (f'{S[i][3]} = {S[i][1]};' if i in sum_ else decl(i)) for i in range(len(S)) if i not in first] + [pad + '}']
    return out, {s[3] for s in S} - {s[3] for _, s in sums}, len(first), len(S)
def dark(t):
    """text of a pixel program -> the text with a question in the parts for bulbs and cones, how many it got, and what it says about them"""
    L = t.split('\n'); F = [i for i, l in enumerate(L) if re.match(r'\s*for \(int guard\d+ = 0; guard\d+ < 128', l)]; done = []; why = []; swap = []
    a = next((i for i in F if any('uint xb = (0x90u >> 0)' in l for l in L[i:i + 30])), None)
    if a is None: return t, 0, ['no loop']
    later = after(L); T, _ = tree(L, a + 1)
    def go(seq):
        for x in seq:
            if isinstance(x, int): continue
            i, inside, other = x
            for part in (inside, other):
                if not part: continue
                if all(isinstance(y, int) for y in part) and len(part) > 30 and any('>> 4) + 3u)[0]' in L[y] for y in part):       # (a lamp with a place: the sun shines nearly everywhere)
                    try:
                        new, used, n, m = block([L[y] for y in part], re.match(r'\s*', L[part[0]])[0])
                        if used & later[i]: raise No(f'{sorted(used & later[i])[0]} is read later')
                        swap.append((part[0], part[-1] + 1, new)); done.append((n, m))
                    except No as e: why.append(str(e))
                else: go(part)
    go(T)
    for p, q, new in sorted(swap, reverse=True): L[p:q] = new
    return '\n'.join(L), len(done), [f'{n} of {m} first' for n, m in done] + why
def tree(L, i):
    """the lines from i on, up to the brace that closes them: a line by its number, or (number of the line that opens, inside, the same for else)"""
    out = []
    while i < len(L):
        l = L[i].strip()
        if l.startswith('}'): return out, i
        if l.endswith('{') and l.count('{') > l.count('}') or l.startswith('{') and l.count('{') > l.count('}'):
            inside, j = tree(L, i + 1); other = None
            if L[j].strip().startswith('} else'):
                if L[j].strip() != '} else {': raise No('a question in an else')
                other, j = tree(L, j + 1)
            out.append((i, inside, other)); i = j + 1
        else: out.append(i); i += 1
    return out, i
def after(L):
    """what is still read after each block: number of the line that opens it (and of its first line inside) -> names"""
    start = next(i for i, l in enumerate(L) if l.startswith('void main() {')); T, _ = tree(L, start + 1); later = {}
    names = lambda x: set(re.findall(REG, x))
    def line(l, out, loop):
        w = l.strip()
        if w == 'break;': return loop[0]
        if w == 'continue;': return loop[1]
        if w.startswith('return') or w == 'discard;': return set() if w == 'discard;' else loop[2]
        if (m := DEF.match(l)) and all(re.match(r'r\d+[lh]? = ', x) for x in w[:-1].split('; ')):          # (there can be two on a line)
            for x in reversed(w[:-1].split('; ')): n, e = x.split(' = ', 1); out = out - {n} | names(e)
            return out
        m = re.match(r'\s*if \(ok\) (r\d+) = (.*); else \1 = (.*);$', l)
        if m: return out - {m[1]} | names(m[2] + m[3])
        return out | names(l)
    def go(seq, out, loop):
        for x in reversed(seq):
            if isinstance(x, int): out = line(L[x], out, loop); continue
            i, inside, other = x; head = L[i].strip()
            if re.match(r'(for|while)\b', head):
                top = names(head) | out
                while True:
                    new = top | go(inside, top, (out, top, loop[2]))
                    if new == top: break
                    top = new
                out = top; continue
            if head.startswith('do'): raise No('another loop')
            always = head.startswith('{'); later[i] = later.get(i, set()) | out
            extra = names(head[1:] if always else head); d = line(head[1:], out, loop) if always else None
            a = go(inside, out, loop)
            if always: out = a | extra
            else: out = names(head) | a | (go(other, out, loop) if other is not None else out)
        return out
    go(T, set(), (set(), set(), set())); return later
