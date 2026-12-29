"""M5: the floating-point and vector half of runtime/la/interpret.c.    interpret.py <exefs of 1.0.1> <out folder>
The translator turns each such instruction into one call of a helper function. This finds out how the numbers in that call follow from the
bits of the instruction word (they are always a fixed number XOR a sum of single bits), writes one line of C per form, and then compares
with the translator for every such word in the game's files. If one differs, the form is split until all agree.
The words come from the player's own files, so the result stays in the ignored build folder.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import collections, re, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'recompiler'))
import gen
from lifter import Lifter, Unsupported
exefs, out = sys.argv[1], Path(sys.argv[2])
BASE = {'rtld': 0x8000000, 'main': 0x8004000, 'subsdk0': 0x9cde000, 'subsdk1': 0xa622000, 'sdk': 0xad37000}
lifter = Lifter(0x8004000)
NUM = re.compile(r'(?<!\w)(0x[0-9a-f]+|\d+)(?=(?:u|ull|ll)?\b)')
literal = lambda w: (w >> 27 & 7) == 3 and not w >> 24 & 3                  # (needs the address: by hand)
data = lambda w: (w >> 25 & 7) == 7
wanted = lambda w: data(w) or (w >> 25 & 5) == 4 and w >> 26 & 1 and not literal(w)

seen = {}
def lift(w):                                                                # -> (text without numbers, numbers)
    if w not in seen:
        try: t = lifter.lift(w, 0x8004000).code; seen[w] = (NUM.sub('@', t), [int(x, 0) for x in NUM.findall(t)])
        except (Unsupported, ValueError, KeyError, TypeError): seen[w] = None
    return seen[w]

words, mods = set(), {}
for name, base in BASE.items():
    m = mods[name] = gen.Module(name, f'{exefs}/{name}', base); words |= {w for w in set(m.words) if wanted(w)}
total = len(words); words = {w for w in words if lift(w)}

# Which bits may be left open, the most first. What fails with one goes on to the next; with 0 every word is its own form.
MASKS = [0x1F7FFF, 0x3FFFFF, 0x1FF3FF, 0x1F03FF, 0x1FE01F, 0x703FF, 0x3FF, 0x3E0, 0x1F, 0]
fits = {0x1F7FFF: lambda w: (w >> 24 & 0x5F) == 0x1F, 0x3FFFFF: lambda w: not data(w), 0x1FF3FF: lambda w: not data(w),
        0x1FE01F: data, 0x703FF: data}
def form(key, mask):
    b = lift(key)
    if not b: return None
    text, nums = b; bits = []
    for i in range(22):
        if mask >> i & 1:
            f = lift(key | 1 << i)
            if not f or f[0] != text or len(f[1]) != len(nums): return None
            bits.append((i, [x ^ y for x, y in zip(f[1], nums)]))
    return text, nums, bits
def value(f, w):
    v = list(f[1])
    for i, d in f[2]:
        if w >> i & 1: v = [x ^ y for x, y in zip(v, d)]
    return f[0], v
forms, left = {}, words                                                     # (mask, key) -> form
for mask in MASKS:
    groups = collections.defaultdict(list); rest = set()
    for w in left:
        if mask not in fits or fits[mask](w): groups[w & ~mask & 0xFFFFFFFF].append(w)
        else: rest.add(w)
    for key, g in groups.items():
        f = form(key, mask)
        if f and all(value(f, w) == lift(w) for w in g): forms[mask, key] = f
        else: rest.update(g)
    left = rest
assert not left
used = [m for m in MASKS if any(k[0] == m for k in forms)]

def number(f, n, suffix):                                                   # the n-th number of a form, as C
    parts, runs = [], collections.OrderedDict(); wide = 'll' in suffix
    for i, d in f[2]:
        d = d[n]
        if d and not d & (d - 1): runs.setdefault(d.bit_length() - 1 - i, []).append(i)
        elif d: parts.append(f'(w >> {i} & 1 ? 0x{d:x}{suffix} : 0)')
    for s, at in runs.items():
        m = sum(1 << i for i in at); v = '(uint64_t)w' if wide else 'w'
        parts.append(f'({v} >> {-s} & 0x{m >> -s:x})' if s < 0 else f'(({v} & 0x{m:x}) << {s})' if s else f'({v} & 0x{m:x})')
    if f[1][n] or not parts: parts.append(f'0x{f[1][n]:x}{suffix}' if f[1][n] > 9 else f'{f[1][n]}{suffix}')
    return parts[0] if len(parts) == 1 else '(' + ' ^ '.join(parts) + ')'
def code(f):
    pieces = f[0].split('@'); t = pieces[0]
    for n, p in enumerate(pieces[1:]):
        s = re.match(r'(ull|ll|u)?', p).group(0); t += number(f, n, s) + p[len(s):]
    return t
same = collections.OrderedDict(); ident = {}                                # forms with the same C share one case
for k in sorted(forms): ident[k] = same.setdefault(code(forms[k]), len(same))
assert len(same) < 65535

# Look every word up once more, the way the C does: the first mask with an entry for it decides.
for w in words:
    m = next(m for m in used if (m, w & ~m & 0xFFFFFFFF) in forms); assert value(forms[m, w & ~m & 0xFFFFFFFF], w) == lift(w), hex(w)

size = 1
while size < 2 * len(forms): size *= 2
table = [None] * size
slot = lambda n, key: ((key ^ n * 0x9E3779B9) * 0x9E3779B1 & 0xFFFFFFFF) >> 32 - size.bit_length() + 1
for (m, key), i in ident.items():
    h = slot(used.index(m), key)
    while table[h]: h = (h + 1) % size
    table[h] = (key, used.index(m), i)
o = ['// Made by tools/m5/interpret.py: how the interpreter does floating-point and vector instructions.', f'#define VECTOR_BITS {size.bit_length() - 1}',
     'static const uint32_t vector_masks[] = { ' + ', '.join(f'0x{~m & 0xFFFFFFFF:08x}u' for m in used) + ' };',
     f'static const struct {{ uint32_t key; uint16_t mask, what; }} vector_forms[{size}] = {{   // mask: number + 1; 0: empty']
o += ['    ' + ' '.join(f'{{0x{e[0]:x},{e[1] + 1},{e[2]}}},' if e else '{0,0,0},' for e in table[i:i + 8]) for i in range(0, size, 8)]
o += ['};', 'static void vector_do(Cpu *c, uint32_t w, unsigned what) {', '    switch (what) {'] + [f'    case {i}: {t} break;' for t, i in same.items()] + ['    }', '}']
sj = sorted({t for m in mods.values() for t in m.setjmp})
o += ['static const uint32_t setjmps[] = { ' + ', '.join(f'0x{a:x}' for a in sj or [0]) + ' };',
      'static const struct { uint32_t from, to; } code_at[] = { ' + ', '.join(f'{{0x{m.lo:x}, 0x{m.hi:x}}}' for m in mods.values()) + ' };']
out.mkdir(parents=True, exist_ok=True); gen.write_if_changed(str(out / 'interpret_forms.h'), '\n'.join(o) + '\n')
print(f'{len(words)} different words, all as the translator does them ({total - len(words)} it does not know either); {len(forms)} forms, {len(same)} cases, setjmp at', *map(hex, sj))
