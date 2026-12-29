"""Makes the converted shaders lighter for the Wii U's graphics chip without changing what they calculate. Two parts, around the converter's own steps (CREDITS.md):
before() works on the converter's text, after() on the text that goes to the compiler; use(M) sets the converter's shortcuts: the exact ones on, those that
change the picture (fewer shadow, blur and shading samples) off. What is done, and why the result stays the same:
- Reads from a table at a calculated place (the lamps) picked one of four numbers with shifts and comparisons, 6 steps a read. Where the place is
  provably a multiple of 16 (followed over every way through the shader), the number is known beforehand, and reads of one row become one read.
- The converter can draw at another size (rscale). Here that is always 1 (draw_wiiu.c), so the sums with it go.
- The chip's own min, max and clamp already do what was spelled out for values that aren't a number (it has a switch for that, which is on in every shader).
- A shader's own constants are filled in, and "times w, divided by w" is left out: both by the converter. (The latter rounds less, so the last bit can differ.)
Tested by tests/test_lean.py. Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import flow, re
import dark, halves, join, share

NUM = r'(?:0x[0-9a-fA-F]+|\d+)u?'
NAME = re.compile(r'[a-z_]\w*')
ASSIGN = re.compile(r'(?:^|(?<=[{;)]))\s*(?:uint |int )?([a-z_]\w*) (<<|[-+|&*])?= ([^;=][^;]*);')
LOOK = re.compile(r'\bcbr\((cb\d+), \((r\d+)\) \+ (\d+)u\)')
MARK = re.compile(r'\b_cbr_(cb\d+)\(\s*\((r\d+) & 0xFFFFFFF0u\) \+ (\d+)u\)')

def peel(s):
    """Without brackets that go round the whole."""
    s = s.strip()
    while s.startswith('('):
        d = 0
        for i, c in enumerate(s):
            d += (c == '(') - (c == ')')
            if not d: break
        if i != len(s) - 1: break
        s = s[1:-1].strip()
    return s
def split(s, op):
    """The parts between operators that are not inside brackets."""
    out, d, at = [], 0, 0
    for i, c in enumerate(s):
        d += (c in '([') - (c in ')]')
        if not d and s.startswith(op, i): out.append(s[at:i]); at = i + len(op)
    return out + [s[at:]]
def zeros(s, known):
    """How many of the lowest four bits of a calculation are sure to be 0. Anything not understood: none."""
    s = peel(s)
    if m := re.fullmatch(NUM, s):
        x = int(s.rstrip('u'), 0); return 4 if not x & 15 else (x & -x).bit_length() - 1
    if NAME.fullmatch(s): return known.get(s, 0)
    if m := re.fullmatch(rf'\(({NUM})\) >= 32u \? 0u : (.*)', s): return zeros(m[2], known)
    if any(c in s.replace('<<', '').replace('>>', '') for c in '?<>=!~^/%'): return 0
    for op, how in ((' | ', min), (' & ', max), ('<<', None), ('>>', None), (' + ', min), (' - ', min), (' * ', None)):
        p = split(s, op)
        if len(p) < 2: continue
        if op in ('<<', '>>'):
            if len(p) != 2: return 0
            n = peel(p[1])
            if not re.fullmatch(NUM, n): return zeros(p[0], known) if op == '<<' else 0
            n = int(n.rstrip('u'), 0); z = zeros(p[0], known)
            return min(4, z + n) if op == '<<' else z if n == 0 else 0
        z = [zeros(x, known) for x in p]
        return min(4, sum(z)) if op == ' * ' else how(z)
    return 0

PUSH = re.compile(r'\s*(ssy|pbk)\[\1_n\+\+\] = (\d+)u;\s*$')
POP = re.compile(r'\bpc = (ssy|pbk)\[--\1_n\]; continue;')
def stacks(L):
    """The Switch's chip keeps lists of places to go on from (after an if, after a loop). Almost always every way to a jump leads to one and the same
    place: then that is written there and the list isn't needed. A list with one jump that differs is left as it was."""
    case = {int(m[1]): i for i, l in enumerate(L) if (m := re.match(r'\s*case (\d+)u:', l))}
    push = {i: (m[1], int(m[2])) for i, l in enumerate(L) if (m := PUSH.match(l))}; pop = {i: m[1] for i, l in enumerate(L) if (m := POP.search(l))}
    if not pop and not push: return L
    if len([l for l in L if re.search(r'\b(ssy|pbk)\[', l)]) != len(push) + len(pop) + 1: return L            # used in a way this doesn't know
    to = halves.ways(L); ends = {i: set() for i in pop}; seen = {(0, (), ())}; work = [(0, (), ())]; bad = set()
    while work:
        i, ssy, pbk = work.pop()
        if i >= len(L): continue
        nxt = to[i]
        if i in push:
            k, x = push[i]
            if k == 'ssy': ssy += (x,)
            else: pbk += (x,)
            if len(ssy) > 16 or len(pbk) > 16: return L
        elif i in pop:
            now = ssy if pop[i] == 'ssy' else pbk; alone = L[i].strip().startswith('pc =')
            if not now: bad.add(pop[i]); ends[i].add(None); nxt = set() if alone else {i + 1}
            else:
                ends[i].add(now[-1]); a = (case[now[-1]], ssy[:-1], pbk) if pop[i] == 'ssy' else (case[now[-1]], ssy, pbk[:-1])
                if a not in seen: seen.add(a); work.append(a)
                nxt = set() if alone else {i + 1}
        for j in nxt:
            a = (j, ssy, pbk)
            if a not in seen: seen.add(a); work.append(a)
        if len(seen) > 300000: return L
    bad |= {pop[i] for i, e in ends.items() if len(e) > 1}
    out = []
    for i, l in enumerate(L):
        if i in push and push[i][0] not in bad: continue
        if i in pop and pop[i] not in bad: l = POP.sub(f'pc = {next(iter(ends[i]), next(iter(case)))}u; continue;', l)       # (no way leads to one without an end)
        out.append(l)
    stacks.left = bad
    return out

def before(text):
    text = re.sub(r'\(gl_FragCoord\[([01])\] - rscale\[0\]\[[23]\]\) / rscale\[0\]\[[01]\]', r'gl_FragCoord[\1]', text)
    text, n = re.subn(r'\buvs\((.*?), rscale\[\d+\]\)', r'nn2(\1)', text)
    if n: text = re.sub(r'^(vec3 nn3\(.*)$', r'\1\nvec2 nn2(vec2 v) { return mix(v, vec2(0.0f), isnan(v)); }', text, count=1, flags=re.M); assert 'vec2 nn2(' in text
    a = text.index('void main() {'); L = text[a:].split('\n'); end = max(i for i, l in enumerate(L) if l.startswith('}')); head, L, tail = L[:1], L[1:end], L[end:]
    L = stacks(L)
    if not LOOK.search(text): return text[:a] + '\n'.join(head + L + tail)
    to = halves.ways(L); n = len(L); state = [None] * (n + 1); state[0] = {}; work = [0]
    while work:
        i = work.pop()
        if i >= n: continue
        now = dict(state[i]); l = L[i]; sets = ASSIGN.findall(l); sure = re.match(r'\s*(?:\{ )?(?:uint |int )?[a-z_]\w* (?:<<|[-+|&*])?= ', l) and not re.search(r'\bif\b|\belse\b', l)
        for v, op, e in sets:
            now[v] = zeros(f'({v}) {op} ({e})' if op else e, now) if sure else 0
        for v in re.findall(r'\b([a-z_]\w*)\s*(?:<<|>>|[-+|&*^/%])?=(?!=)', l):         # set in some way that wasn't understood
            if v not in {x[0] for x in sets}: now[v] = 0
        for j in to[i]:
            old = state[j]; new = now if old is None else {v: min(z, now.get(v, 0)) for v, z in old.items() if min(z, now.get(v, 0))}
            if old is None: new = {v: z for v, z in now.items() if z}
            if new != old: state[j] = new; work.append(j)
    for i, l in enumerate(L):
        if state[i] is not None and l.count('cbr(') == 1: L[i] = LOOK.sub(lambda m: f'cbr({m[1]}, ({m[2]} & 0xFFFFFFF0u) + {m[3]}u)' if state[i].get(m[2]) == 4 and int(m[3]) < 1 << 16 and int(m[3]) % 4 == 0 else m[0], l)
    return text[:a] + '\n'.join(head + L + tail)

STRAIGHT = True
SHARE = True
JOIN = True
DARK = False                                                    # (dark.py: no faster on the console, so far)
JOINED = 0                                                      # how many ifs went, since somebody set it to 0
def after(text):
    text = MARK.sub(lambda m: f'_cbl_{m[1]}(uint(int({m[2]}) >> 4) + {int(m[3]) >> 4}u)[{int(m[3]) >> 2 & 3}]', text)       # (with its sign: a place before the start wraps round)
    text = re.sub(r'^(\s*c[0-3]\[[012]\]\s*=\s*)(.+);$', r'\1_latte_sanitize_c0(\2);', text, flags=re.M)         # as the converter does it without its shortcuts: not the alpha
    text = re.sub(r'^float fmin\(float a, float b\) \{.*\}$', 'float fmin(float a, float b) { return min(a, b); }', text, flags=re.M)
    text = re.sub(r'^float fmax\(float a, float b\) \{.*\}$', 'float fmax(float a, float b) { return max(a, b); }', text, flags=re.M)
    text = re.sub(r'^float saturate\(float x\) \{.*\}$', 'float saturate(float x) { return clamp(x, 0.0f, 1.0f); }', text, flags=re.M)
    text = re.sub(r'^vec2 uvs\(vec2 uv, vec4 s\) \{ vec2 u = .*\}$', 'vec2 uvs(vec2 uv, vec4 s) { return mix(uv, vec2(0.0f), isnan(uv)); }', text, flags=re.M)
    if not STRAIGHT: return text
    text = flow.straight(text)[0]
    if JOIN and 'gl_Position' not in text:                      # (pixel programs only: a vertex program has to be the same one in every pair, or a surface isn't where its depth is)
        global JOINED
        text, n = join.join(text); JOINED += n
    if SHARE: text = share.share(text)[0]
    if DARK and 'gl_Position' not in text and 'cb0[82][0]' in text:
        try: text = dark.dark(text)[0]
        except dark.No: pass
    return text

def use(M):
    """The converter (maxwell_to_latte) with only its exact shortcuts, and after() at the end."""
    if getattr(M, 'lean', None): return
    M.lean = True
    whole = M.sanitize_glsl_stage; prune = M.prune_latte_nan_guards_in_body
    M.optimize_9tap_shadow_pcf = lambda body, *a, **k: (body, False)
    M.optimize_20tap_bokeh_dof = M.optimize_12tap_ssao = lambda body, *a, **k: (body, False)
    M.hoist_early_discard = lambda src: (src, False)
    M.prune_latte_nan_guards_in_body = lambda *a, **k: prune(*a, **(k | dict(skip_sanitize_c0=True)))
    def sanitize(*a, **k):
        text, info = whole(*a, **k); return after(text), info
    M.sanitize_glsl_stage = sanitize
