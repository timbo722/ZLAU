"""Asks each question once. join(text) -> (text, how many ifs are gone).
On the Switch every single instruction can say "only if p0", for free. As text each of those becomes an if of its own, thirty in a row are normal, and the Wii U's
chip jumps for each of them. Here the ones about the same p0 are brought together into one if with an else, by moving instructions past others they have
nothing to do with: neither reads or writes what the other writes. Where only the name of a register is in the way (it is used again for something else), the
later one gets a name of its own. The sums themselves stay as they are, so every result keeps all its bits.
Works on the text that flow.straight leaves; anything it doesn't know stays where it is, and nothing is moved past it.
The way of doing it is the usual one of compilers (if-conversion backwards, register renaming).
Tested by tests/test_lean.py --ends. Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import re
from share import TARGET, WORD, Unknown, parse

ASK = re.compile(r'^\s*if \((!?)\(?(!?)(p\d+)\)?\) \{$')
LOCAL = re.compile(r'\b(?:uint|int|float|bool|[iu]?vec[234]) (\w+)(?=\s*[=;,])')
AWAY = re.compile(r'\b(break|continue|discard|return|for|while|do|switch)\b')
FULL = re.compile(r'^\s*(r\d+[hl]?) = ')
LEAST = 4                                                       # fewer ifs in a row than this aren't worth it

def undo(L):
    """do { ...; break; } while (false) is only the middle, if nothing else in it jumps"""
    a = [i for i, l in enumerate(L) if l.strip() == 'do {']; b = [i for i, l in enumerate(L) if l.strip() == '} while (false);']
    if len(a) != 1 or len(b) != 1 or b[0] < a[0]: return L
    inside = L[a[0] + 1:b[0]]; jumps = [i for i, l in enumerate(inside) if re.search(r'\b(break|continue|for|while|switch)\b', l)]
    if len(jumps) != 1 or inside[jumps[0]].strip() != 'break;' or any(l.strip() for l in inside[jumps[0] + 1:]): return L
    return L[:a[0]] + inside[:jumps[0]] + L[b[0] + 1:]

def lines(n, out):
    if n[0] == 's': out.append(n[1])
    elif n[0] == 'x': out += n[1]
    else:
        out.append(n[1])
        for t in n[2]: lines(t, out)
        end = re.match(r'\s*', n[1])[0] + '}'
        if n[0] == 'if' and n[3] is not None:
            out.append(end + ' else {')
            for t in n[3]: lines(t, out)
        out.append(end)
    return out

class One:
    """One instruction: its lines, what it reads and writes, and what it asks (None, or name of p, which way)"""
    def __init__(self, n, ask):
        self.lines = lines(n, []); self.ask = ask; own = set()
        for l in self.lines: own |= set(LOCAL.findall(l))
        self.writes = {x for l in self.lines for x in TARGET.findall(l)} - own
        self.reads = {w for l in self.lines for w in WORD.findall(l)} - own
        self.sets = set()                                       # what it writes in any case, without looking at what was there
        if not any(re.search(r'\bif\b|\?.*;.*=', l) for l in self.lines):
            m = [FULL.match(l) for l in self.lines]; k = [x[1] for x in m if x]
            read = {w for l, x in zip(self.lines, m) for w in WORD.findall(l.split(' = ', 1)[1] if x else l)}
            self.sets = {x for x in k if k.count(x) == 1 and x not in read}; self.reads -= self.sets
            if n[0] == 's' and not self.sets and k: self.again = k[0]      # (r1 = r1 + ...: a new name is fine too)
    again = None
    def rename(self, names, sets):
        """names: what the registers are called by now; sets: the new names of what it writes"""
        change = lambda l, n=names: WORD.sub(lambda m: n.get(m[0], m[0]), l)
        def line(l):
            m = FULL.match(l)
            if not m or m[1] not in sets: return change(l)
            head, rest = l.split(' = ', 1); return head.replace(m[1], sets[m[1]]) + ' = ' + change(rest)
        self.lines = [line(l) for l in self.lines]
        self.reads = {names.get(w, w) for w in self.reads}; self.writes = {sets.get(w, names.get(w, w)) for w in self.writes}

def fits(n):
    return not any(AWAY.search(l) for l in lines(n, []))

class Work:
    def __init__(self): self.gone = 0; self.new = []
    def tree(self, t):
        """The same list with every run of instructions put in order; what is no simple instruction ends a run"""
        out = []; run = []; asks = 0
        def close():
            nonlocal run, asks
            if asks >= LEAST: out.extend(self.run(run, asks))
            else: out.extend(n for n, _, _ in run)
            run = []; asks = 0
        for n in t:
            m = ASK.match(n[1]) if n[0] == 'if' else None
            if n[0] in 'sx' and fits(n): run.append((n, None, None))
            elif m and fits(n): run.append((n, m[3], bool(m[1]) == bool(m[2]))); asks += 1
            else:
                close()
                if n[0] != 'x' and n[0] != 's':
                    n = list(n); n[2] = self.tree(n[2])
                    if n[0] == 'if' and n[3] is not None: n[3] = self.tree(n[3])
                out.append(n)
        close(); return out
    def run(self, run, asks):
        ones = []
        for n, p, way in run:
            if p is None: ones.append(One(n, None)); continue
            for part, w in ((n[2], way), (n[3] or [], not way)):
                for x in part:
                    ones.append(One(x, (p, w)))
                    if p in ones[-1].writes: return [n for n, _, _ in run]
        names = {}; used = set(); indent = re.match(r'\s*', run[0][0][1] if run[0][0][0] != 'x' else run[0][0][1][0])[0]
        for o in ones:                                          # a register that is used again gets a new name
            old = {k: v for k, v in names.items()}
            sets = {}
            for w in sorted(o.sets | ({o.again} if o.again else set())) if o.ask is None else ():
                if w in used: sets[w] = f'{w}_{len(self.new) + 1}'; self.new.append(sets[w])
            o.rename(old, sets); names.update(sets)
            used |= {re.sub(r'_\d+$', '', w) for w in o.reads | o.writes if re.match(r'r\d', w)}
        for reg, name in names.items():
            e = One(['s', f'{indent}{reg} = {name};', reg, name], None); ones.append(e)
        parts = []                                              # [what it asks or None, the instructions]
        wrote = {}; read = {}                                   # name -> [(part, which way)]
        version = {}
        for o in ones:
            key = (o.ask[0], version.get(o.ask[0], 0)) if o.ask else None; low = 0
            def other(way): return way is not None and key is not None and way[0] == key and way[1] != o.ask[1]      # never both at once
            for w in o.reads | ({o.ask[0]} if o.ask else set()):
                for k, way in wrote.get(w, ()):
                    if not other(way): low = max(low, k + (parts[k][0] != key))
            for w in o.writes:
                for k, way in wrote.get(w, []) + read.get(w, []):
                    if not other(way): low = max(low, k + (parts[k][0] != key))
            k = next((k for k in range(low, len(parts)) if parts[k][0] == key), None)
            if k is None: parts.append([key, []]); k = len(parts) - 1
            parts[k][1].append(o); way = (key, o.ask[1]) if key else None
            for w in o.reads | ({o.ask[0]} if o.ask else set()): read.setdefault(w, []).append((k, way))
            for w in o.writes: wrote.setdefault(w, []).append((k, way))
            for w in o.writes:
                if re.match(r'p\d+$', w): version[w] = version.get(w, 0) + 1
        out = []; ifs = 0
        for key, some in parts:
            if key is None: out.append(['x', [l for o in some for l in o.lines]]); continue
            ifs += 1; yes, no = [[l for o in some if o.ask[1] == w for l in o.lines] for w in (True, False)]
            if yes: out.append(['x', [f'{indent}if ({key[0]}) {{'] + yes + ([f'{indent}}} else {{'] + no if no else []) + [indent + '}']])
            else: out.append(['x', [f'{indent}if (!{key[0]}) {{'] + no + [indent + '}']])
        self.gone += asks - ifs; return out

def join(text):
    if text.count('void main() {') != 1: return text, 0
    a = text.index('void main() {'); L = undo(text[a:].split('\n')); end = max(i for i, l in enumerate(L) if l.startswith('}'))
    first = next((i for i in range(1, end) if not re.match(r'\s*(uint|bool|float|int) \w+ = \w+(\.\w+)?;$', L[i])), end)
    try:
        w = Work(); t = w.tree(parse(L[first:end]))
    except Unknown: return text, 0
    if w.gone <= 0: return text, 0
    body = []
    for n in t: lines(n, body)
    new = [f'  {"float" if re.match(r"r[0-9]+[hl]", x) else "uint"} {x} = {"0.0f" if re.match(r"r[0-9]+[hl]", x) else "0u"};' for x in w.new]
    return text[:a] + '\n'.join(L[:first] + new + body + L[end:]), w.gone
