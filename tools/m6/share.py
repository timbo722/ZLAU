"""Works out once what a shader works out several times. share(text) -> (text, how many were moved or reused).
The game's lighting programs go through a list of lamps for every pixel, and in every round they repeat sums that have nothing to do with the lamp: the
roughness, the color without the lamp, the angle to the eye. The Switch's compiler did that to keep fewer registers in use. Here the same sum of the same
numbers is done once: before the loop if nothing in it changes inside the loop, else at the first place that every later use has behind it.
Every result keeps all its bits: the sums themselves are not touched, only where they are done. Nothing is moved that reads a texture, a derivative or
anything else that depends on the place (a table of numbers doesn't). Works on the text that flow.straight leaves (if, else, for and break only); anything it doesn't know stays as it is
and counts as changing whatever it writes.
The way of doing it is the usual one of compilers (value numbering, loop-invariant code motion).
Tested by tests/test_lean.py. Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import re

SET = re.compile(r'^\s*(r\d+[hl]?) = (.*);$')
TARGET = re.compile(r'\b([A-Za-z_]\w*)(?:\[[^\]]*\])*\s*(?:<<|>>|[-+|&*^/%])?=(?!=)')
WORD = re.compile(r'\b[A-Za-z_]\w*\b')
REG = re.compile(r'r\d+[hl]?$|p\d+$|cc[zs]?$')
PURE = {'as_u', 'as_f', 'fma', 'fmin', 'fmax', 'min', 'max', 'abs', 'sqrt', 'saturate', 'clamp', 'hf', 'uintBitsToFloat', 'floatBitsToUint', 'int', 'uint', 'float', 'trunc', 'floor',
        '_latte_rcp', '_latte_inversesqrt', '_latte_sqrt', '_latte_log2', '_latte_exp2', '_latte_ceil', 'true', 'false', 'ffmz', 'fmz'}
CONST = re.compile(r'cb\d+$|v\d+$')
PAIR = re.compile(r'^(\s*)\{ float n0 = (.*?); float n1 = (.*?); (r\d+[hl]) = n0; (r\d+[hl]) = n1; \}$')
FREE = re.compile(r'as_[uf]|hf|uintBitsToFloat|floatBitsToUint')

class Unknown(Exception): pass

def parse(L):
    """Lines -> tree of ['s', line, name, sum], ['x', lines], ['if', line, then, else or None], ['for', line, body]"""
    at = 0
    def block(depth):
        nonlocal at
        out = []
        while at < len(L):
            l = L[at]; s = l.strip()
            if s == '}' or s.startswith('} else'): return out
            at += 1
            if not s: continue
            if m := PAIR.match(l):
                if not re.search(rf'\b{m[4]}\b', m[3]) and m[4] != m[5]:
                    for name, e in ((m[4], m[2]), (m[5], m[3])): out.append(['s', f'{m[1]}{name} = {e};', name, e])
                    continue
            if re.match(r'(if|for) \(.*\) \{$', s):
                then = block(depth + 1); other = None
                if at >= len(L): raise Unknown('an end is missing')
                if L[at].strip() == '} else {': at += 1; other = block(depth + 1)
                if at >= len(L) or L[at].strip() != '}': raise Unknown('an end is missing: ' + (L[at] if at < len(L) else ''))
                at += 1
                if s.startswith('for'):
                    if other is not None: raise Unknown('else after for')
                    out.append(['for', l, then])
                else: out.append(['if', l, then, other])
            elif m := SET.match(l): out.append(['s', l, m[1], m[2]])
            else:
                lines = [l]; d = l.count('{') - l.count('}')
                if d and not s.startswith('{'): raise Unknown('a line of another kind: ' + s[:60])
                while d > 0:
                    if at >= len(L): raise Unknown('a block without an end')
                    lines.append(L[at]); d += L[at].count('{') - L[at].count('}'); at += 1
                if any(re.search(r'\b(for|while|switch|do)\b', x) for x in lines): raise Unknown('a loop on one line')
                out.append(['x', lines])
        return out
    tree = block(0)
    if at != len(L): raise Unknown('too many ends')
    return tree

def targets(tree):
    out = set()
    for n in tree:
        if n[0] == 's': out.add(n[2])
        elif n[0] == 'x': out.update(x for l in n[1] for x in TARGET.findall(l))
        else:
            out.update(TARGET.findall(n[1].split('(', 1)[1]) if n[0] == 'for' else [])
            for t in n[2:4 if n[0] == 'if' else 3]: out |= targets(t or [])
    return out
def leaves(tree):
    """Does the way through it never come out at the end?"""
    if not tree: return False
    n = tree[-1]
    if n[0] == 'x': return bool(re.match(r'\s*(break|continue|return)\s*;\s*$', n[1][-1]))
    return n[0] == 'if' and n[3] is not None and leaves(n[2]) and leaves(n[3])
def cost(e):
    """Roughly how many of the chip's operations"""
    e = FREE.sub('', e)
    return len(re.findall(r' [-+*&|^] |<<|>>|\?| [<>=!]=? |\b(?:fma|fmin|fmax|min|max|sqrt|trunc|floor|_latte_\w+|ffmz|fmz|_cbl_cb\d+)\b', e))

class Work:
    def __init__(self, least=1, alone=True):
        self.table = {}; self.level = [0]; self.count = 0; self.least = least; self.alone = alone; self.uses = {}; self.names = {}; self.new = 0
    def fresh(self, depth):
        self.level.append(depth); return len(self.level) - 1
    def number(self, e, env, depth):
        """The number of a sum: the same for the same sum of the same numbers. None: it depends on more than its numbers."""
        lev = 0; parts = []
        for w in WORD.findall(e):
            if REG.match(w):
                v = env.get(w)
                if v is None: v = env[w] = self.fresh(0)
                parts.append(v); lev = max(lev, self.level[v])
            elif not (w in PURE or CONST.match(w) or re.fullmatch(r'_cbl_cb\d+', w) or re.fullmatch(r'0x\w+|[ef]|u', w)): return None
        k = REGS.sub('@', e), tuple(parts)
        if k not in self.table: self.level.append(lev); self.table[k] = len(self.level) - 1
        return self.table[k]
    def walk(self, tree, env, depth):
        """Gives every sum its number (n[4]) and the tree what it needs to know"""
        for n in tree:
            if n[0] == 's':
                e = n[3]
                v = env.get(e) if REG.match(e) else self.number(e, env, depth)
                if REG.match(e) and v is None: v = env[e] = self.fresh(0)
                known = v is not None and not REG.match(e)
                del n[4:]; n.append(v if known else None); n.append(None)
                if known: n[5] = [(w, env[w]) for w in dict.fromkeys(WORD.findall(e)) if REG.match(w)]
                env[n[2]] = v if v is not None else self.fresh(depth)
            elif n[0] == 'x':
                for x in {x for l in n[1] for x in TARGET.findall(l)}: env[x] = self.fresh(depth)
            elif n[0] == 'if':
                a, b = dict(env), dict(env); self.walk(n[2], a, depth); self.walk(n[3] or [], b, depth)
                la, lb = leaves(n[2]), leaves(n[3] or [])
                if la and not lb: new = b
                elif lb and not la: new = a
                else:
                    new = {}
                    for w in set(a) | set(b):
                        x, y = a.get(w), b.get(w)
                        if x is None or y is None: x = y = env.get(w) or x or y if w not in targets(n[2]) | targets(n[3] or []) else None
                        new[w] = x if x is not None and x == y else self.fresh(depth)
                env.clear(); env.update(new)
            else:
                t = targets([n]); del n[3:]; n.append(dict(env))        # what the registers hold before the loop
                for x in t: env[x] = self.fresh(depth + 1)
                inside = dict(env); self.walk(n[2], inside, depth + 1)
                for w, v in inside.items():
                    if w not in t and w not in env: env[w] = v
                for x in t: env[x] = self.fresh(depth)

    # ---- where each is done: `have` holds what is ready at this place {number: name}
    def gather(self, tree, depth, out):
        """The sums in a loop that nothing inside it changes, in order"""
        for n in tree:
            if n[0] == 's':
                if n[4] is not None and self.level[n[4]] < depth: out.append(n)
            elif n[0] != 'x':
                for t in n[2:4 if n[0] == 'if' else 3]: self.gather(t or [], depth, out)
    def name(self): self.new += 1; return f'w{self.new}'
    def later(self, tree, seen):
        for n in tree:
            if n[0] == 's':
                if n[4] is not None: seen[n[4]] = seen.get(n[4], 0) + 1
            elif n[0] != 'x':
                for t in n[2:4 if n[0] == 'if' else 3]: self.later(t or [], seen)
    def write(self, tree, have, depth, after):
        """after: how often each number comes again behind this tree, where what is ready here still is"""
        rest = [None] * len(tree); seen = dict(after)
        for i in range(len(tree) - 1, -1, -1):
            rest[i] = dict(seen); self.later([tree[i]], seen)
        out = []
        for i, n in enumerate(tree):
            if n[0] == 'x': out += n[1]; continue
            pad = re.match(r'\s*', n[1])[0]
            if n[0] == 's':
                v = n[4]
                if v is None or cost(n[3]) < self.least: out.append(n[1])
                elif v in have: out.append(f'{pad}{n[2]} = {have[v]};'); self.count += 1
                elif rest[i].get(v):
                    have[v] = self.name(); kind = 'float' if n[2][-1] in 'hl' else 'uint'
                    out += [f'{pad}{kind} {have[v]} = {n[3]};', f'{pad}{n[2]} = {have[v]};']
                else: out.append(n[1])
            elif n[0] == 'if':
                out.append(n[1]); out += self.write(n[2], dict(have), depth, {})
                if n[3] is not None: out.append(pad + '} else {'); out += self.write(n[3], dict(have), depth, {})
                out.append(pad + '}')
            else:
                still = []; self.gather(n[2], depth + 1, still); first = {}
                for s in still: first.setdefault(s[4], s)
                want = {v: s for v, s in first.items() if v not in have and cost(s[3]) >= self.least}
                done = {}; holds = {}
                for w, v in n[3].items(): holds.setdefault(v, w)
                def ready(v, reg):
                    """What holds number v before the loop: a name of ours, or a register. None: nothing"""
                    return have.get(v) or done.get(v) or (reg if n[3].get(reg, v) == v and reg not in inner else holds.get(v))
                inner = {w for w in targets([n]) if w not in n[3]}
                for v, s in first.items():              # (in the order of the text: what a sum needs comes before it)
                    if v in have: continue
                    e = s[3]; names = {w: ready(x, w) for w, x in s[5]}
                    if None in names.values(): continue
                    e = re.sub(r'\br\d+[hl]?\b|\bp\d+\b|\bcc[zs]?\b', lambda m: names.get(m[0], m[0]), e)
                    if v in want: done[v] = self.name(); out.append(f'{pad}{"float" if s[2][-1] in "hl" else "uint"} {done[v]} = {e};'); self.count += 1
                    else: done[v] = e if re.fullmatch(r'\w+', e) else f'({e})'
                have.update({v: x for v, x in done.items() if v in want})      # (they stay ready behind the loop)
                inside = dict(have); inside.update(done)
                out.append(n[1]); out += self.write(n[2], inside, depth + 1, {}); out.append(pad + '}')
        return out

REGS = re.compile(r'\b(?:r\d+[hl]?|p\d+|cc[zs]?)\b')

def share(text):
    a = text.index('void main() {'); L = text[a:].split('\n'); end = max(i for i, l in enumerate(L) if l.startswith('}'))
    first = next((i for i in range(1, end) if re.match(r'\s*(r\d+ = |\{)', L[i])), None)
    if first is None: return text, 0
    try: tree = parse(L[first:end])
    except Unknown: return text, 0
    w = Work(); w.walk(tree, {}, 0)
    body = w.write(tree, {}, 0, {})
    return text[:a] + '\n'.join(L[:first] + body + L[end:]), w.count
