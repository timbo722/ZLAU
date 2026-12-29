"""M5: which functions go into the console build, and which of them in the fast form.
    lists.py <build/m5> <exefs of 1.0.1> <list of the functions that ran> <ZLAA's recompiler/hot/909E904AF78AC1B8.txt> <folder with counted instructions>
Used: all that ran in our own runs, in ZLAA's recorded play, or in runtime/la/interpret.c (its names in a log, collected in <build/m5>/seen.txt),
plus what those can reach in one step by a direct call or by an address taken in their code. The room that is left, up to ROOM, goes to
the other methods in the same tables of methods, then to one step more from all of these, the smallest first. What is not on the list still works, but slowly: the interpreter runs it.
Fast: those that did most of the work in the areas counted in M3. Writes lists/<file>.use and .hot. Copyright (C) 2026 ZLAU contributors.
GPL-3.0-or-later: see LICENSE."""
import bisect, collections, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'recompiler'))
import gen
out, exefs, ran, rec, count = Path(sys.argv[1]), *sys.argv[2:6]
BASE = {'main': 0x8004000, 'subsdk0': 0x9cde000, 'subsdk1': 0xa622000, 'sdk': 0xad37000}
rd = lambda f: {int(l, 16) for l in open(f) if l[0] != '#'}
work = collections.Counter()
for p in Path(count).glob('*/m3.funcs'):
    for l in open(p):
        k = l.split(); work[int(k[2], 16)] += int(k[3])
seen = out / 'seen.txt'
use = rd(ran) | rd(rec) | set(work) | (rd(seen) if seen.exists() else set())
hot = [a for a, n in work.most_common() if n / 8 / 590 >= 5]                 # 5 instructions per frame, on average
ROOM = 14.55 * 2**20                                                        # of ARM code: about 61.5 MiB to load, and 62 is the most that is known to start
L = out / 'lists'; L.mkdir(parents=True, exist_ok=True)
sure, maybe, size, reach = {}, [], {}, {}
for name, base in BASE.items():
    m = gen.Module(name, f'{exefs}/{name}', base); ent = gen.discover_entries(m)[0]; starts = sorted(ent)
    size.update({a: ent[a][0] - a for a in ent})
    mine = use & set(ent)
    def callees(a, m=m, ent=ent):
        for pc in range(a, ent[a][0], 4):
            w = m.word(pc)
            if w >> 26 in (5, 37) and (t := pc + gen.sext26(w) * 4) in ent: yield t         # b, bl
    taken, page = collections.defaultdict(set), {}                          # function -> addresses it makes with adrp, add
    for i, w in enumerate(m.words):
        pc = m.lo + i * 4
        if w & 0x9F000000 == 0x90000000:
            n = (w >> 5 & 0x7FFFF) << 2 | w >> 29 & 3; n -= (n >> 20) << 21; page[w & 31] = (pc & ~0xFFF) + (n << 12), i
        elif w & 0xFFC00000 == 0x91000000 and (w >> 5 & 31) in page:
            p, at = page[w >> 5 & 31]; t = p + (w >> 10 & 0xFFF)
            if i - at <= 8 and t in ent: taken[starts[bisect.bisect_right(starts, pc) - 1]].add(t)
    slots = {off: base + add for off, typ, _, add in m.nso.relocs if typ == 1027 and base + add in ent}
    tables = []                                                             # function pointers next to each other
    for o in sorted(slots):
        if o - 8 in slots: tables[-1].append(slots[o])
        else: tables.append([slots[o]])
    near = {t for a in mine for t in taken.get(a, ())}; near |= {t for a in mine | near for t in callees(a)}
    sure[name] = mine | near
    reach[name] = lambda have, taken=taken, callees=callees: ({t for a in have for t in taken.get(a, ())} | {t for a in have for t in callees(a)}) - have
    others = {a for t in tables if not sure[name].isdisjoint(t) for a in t} - sure[name]
    maybe += [(size[a], name, a) for a in others]
    print(name, len(mine), 'ran,', len(near - mine), 'more within their reach,', sum(a in ent for a in hot), 'fast')
    (L / f'{name}.hot').write_text(''.join(f'0x{a:x}\n' for a in hot if a in ent), newline='\n')
total = sum(size[a] for s in sure.values() for a in s)
for what in ('other methods', 'one step further'):
    n = 0
    for k, name, a in sorted(maybe):
        if total + k > ROOM: break
        sure[name].add(a); total += k; n += 1
    print(n, 'of', len(maybe), what); maybe = [(size[a], name, a) for name in sure for a in reach[name](sure[name])]
for name, s in sure.items(): (L / f'{name}.use').write_text(''.join(f'0x{a:x}\n' for a in sorted(s)), newline='\n')
print(sum(map(len, sure.values())), 'functions,', round(total / 2**20, 2), 'MiB of ARM code')
