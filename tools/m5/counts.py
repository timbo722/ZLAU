"""After gen.py: loops that count down to nothing do it in 32 bits.   counts.py <build/m5/gen>
The game counts many loops in a 64-bit register: subs x, x, 1; b.ne. On the Wii U that is two registers and the carry bit between them, and the
compiler puts up to 40 other instructions between setting the carry and using it. One such loop once didn't stop on the real console (28 Dec 2026,
build log: it should have made 85 rounds) and wrote over 60 MiB. No loop here goes round four billion times, so the lower half alone is enough: nothing
is carried any more. Changes the files in place; a second run finds nothing left to do.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import re, sys
from pathlib import Path

HEAD = r'\{ uint64_t _fa = \(uint64_t\)\((?P<r>_x\d+)\), _fb = \(uint64_t\)\(0x(?P<n>[0-9a-f]+)ull\), _fr = \(uint64_t\)\(_fa (?P<op>[-+]) _fb\); (?P=r) = _fr; '
KEPT = re.compile(HEAD + r'_fc(?P<c>\d+) = \(\(_fa != _fb\)\); \}')
NOW = re.compile(HEAD + r'if \(_fr != 0ull\) (?P<go>\{ (?:__asm__ volatile\([^;]*\); )?goto (?P<to>L_[0-9a-f]+); \}) \}')
START = re.compile(r'^void f_[0-9a-f]+\w*\(Cpu[^;{]*\{', re.M)

# The loop that ran on, and what it has: the count in memory that it began with, where it reads and writes. A count above a million is wrong: it stops
# before it writes anything, and the log says what was wrong (watch_wiiu.c).
TRAPS = {'L_93e01b0': 'HLD32((uint32_t)_x20 + 0x4u), (uint32_t)_x8, (uint32_t)_x9'}
DECLARE = 'extern void loop_ran_on(uint32_t at, uint32_t left, uint32_t began, uint32_t from, uint32_t to) __attribute__((weak));\n'

def trap(s):
    for label, what in TRAPS.items():
        at = s.find(f'\n{label}:;')
        if at < 0 or 'loop_ran_on(0x' in s: continue
        m = re.compile(r'(uint32_t _n = \(uint32_t\)(_x\d+) - 0x1u; )(_x\d+ = \(uint64_t\)_n;)').search(s, at)
        if not m: continue                                     # (its rare form for unusual rounding, which takes another way)
        s = s[:m.end(1)] + f'if (__builtin_expect(_n >= 0x100000u, 0)) {{ if (loop_ran_on) loop_ran_on(0x{label[2:]}u, _n, {what}); _n = 0u; }} ' + s[m.start(3):]
        k = s.rfind('#include', 0, at); k = s.index('\n', k) + 1
        s = s[:k] + DECLARE + s[k:]
    return s

def widen(m):
    return f"{m['r']} = (uint64_t)_n;" if m['op'] == '-' else f"{m['r']} = (uint64_t)(int64_t)(int32_t)_n;"       # (one that counts up began below zero)

def mend(s):
    starts = [m.start() for m in START.finditer(s)] + [len(s)]
    done = 0
    def back(pos, label):                                      # a loop: the label stands before the jump, in the same function
        at = max([x for x in starts if x <= pos], default=0)
        return s.rfind(f'\n{label}:;', at, pos) >= 0
    out, last = [], 0
    for m in sorted([*KEPT.finditer(s), *NOW.finditer(s)], key=lambda m: m.start()):
        if m.re is KEPT:
            if m['op'] != '-': continue
            j = re.compile(rf"if \(_fc{m['c']}\) \{{ (?:__asm__ volatile\([^;]*\); )?goto (L_[0-9a-f]+); \}}").search(s, m.end(), m.end() + 20000)
            if not j or not back(m.start(), j[1]): continue
            tail = f"_fc{m['c']} = _n != 0u; }}"
        else:
            if not back(m.start(), m['to']): continue
            tail = f"if (_n != 0u) {m['go']} }}"
        out += [s[last:m.start()], f"{{ uint32_t _n = (uint32_t){m['r']} {m['op']} 0x{m['n']}u; {widen(m)} {tail}"]
        last = m.end(); done += 1
    return ''.join(out) + s[last:], done

if __name__ == '__main__':
    n = 0
    for f in sorted(Path(sys.argv[1]).glob('*/*.c')):
        s = f.read_text(encoding='utf-8')
        t, k = mend(s)
        t = trap(t)
        if t != s: f.write_text(t, encoding='utf-8', newline='\n'); n += k
    print(f'counts: {n} loops count in 32 bits')
