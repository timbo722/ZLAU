"""Vector code, one 32-bit lane at a time. The ordinary fast form keeps the 32 vector registers in memory, and each instruction fetches, turns
round, converts and stores all of its lanes. Here, within one straight piece of code, every lane is a local variable of C: moving lanes about
(MOV, INS, DUP, EXT, ZIP, TBL...) costs nothing, and the compiler leaves out what nobody uses. Before anything this file doesn't know, and at the
end of the piece, the registers go back to memory.

plan(...) says which instructions of a function are done this way; State does one piece of code.
A lane is ('c', bits), or a key of State.forms: {form: name of a local}. Forms: r: as in the game's memory (the bytes turned round on the Wii U),
u: a number, f: a float, b: 0 or 1, meaning no or all bits. C side: runtime/include/lanes.h.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import re, struct
import capstone

_md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
ZERO, ONES = ('c', 0), ('c', 0xFFFFFFFF)
V = r'v(\d+)\.(\d*)([bhsd])(?:\[(\d+)\])?'
_v, _s = re.compile(V), re.compile(r'([qdshb])(\d+)')
_ld = re.compile(r'turbo_v_ld_m\(c, mem, ([234]), (\d+), (.+?)\);(?= |$)')
_ld1 = re.compile(r'turbo_v_ld1_m\(c, mem, 2, (\d), (\d+), \(uint32_t\)ea\);')
_ld1r = re.compile(r'turbo_v_ld1r_s\(mem, \(uint32_t\)ea, &c->v\[(\d+)\], ([01])\);')
_st = re.compile(r'turbo_v_st_m\(c, mem, ([234]), (\d+), (.+?)\);(?= |$)')
_st1 = re.compile(r'turbo_v_st1_m\(c, mem, 2, (\d), (\d+), \(uint32_t\)ea\);')
_st2 = re.compile(r'turbo_v_st2_2s\(mem, \(uint32_t\)ea, &c->v\[(\d+)\], &c->v\[(\d+)\]\);')
_get = re.compile(r'v_get32\(&c->v\[(\d+)\], (\d)\)')
_set = re.compile(r'v_set32\(&c->v\[(\d+)\], (.+)\);$')
_set64 = re.compile(r'v_set64\(&c->v\[(\d+)\], (.+)\);$')
_from = re.compile(r'turbo_fp_fromint_s\(c, (\d+), (.+), 32, ([01]), 0\);$')      # (register, number, its bits, unsigned?, bits after the point)
_dup = re.compile(r'turbo_v_copy_dup_gen_s\(&c->v\[(\d+)\], (.+), ([01])\);$')
TWO = {'fmul': '({a} * {b})', 'fadd': '({a} + {b})', 'fsub': '({a} - {b})', 'fdiv': '({a} / {b})', 'fmax': 'ln_max({a}, {b})', 'fmin': 'ln_min({a}, {b})',
       'fmaxnm': 'ln_maxnm({a}, {b})', 'fminnm': 'ln_minnm({a}, {b})', 'fabd': '__builtin_fabsf({a} - {b})', 'frecps': 'ln_recps({a}, {b})', 'frsqrts': 'ln_rsqrts({a}, {b})',
       'fnmul': 'ln_neg({a} * {b})'}
ONE = {'fneg': 'ln_neg({a})', 'fabs': '__builtin_fabsf({a})', 'fsqrt': 'turbo_f32_sqrt({a})', 'frsqrte': 'ln_rsqrte(c, {a})', 'frecpe': 'ln_recpe(c, {a})'}
CMP = {'fcmgt': '>', 'fcmge': '>=', 'fcmeq': '==', 'fcmlt': '<', 'fcmle': '<='}
LOGIC = ('and', 'orr', 'eor', 'bic', 'orn', 'bsl', 'bit', 'bif', 'mvn', 'not')
MOVES = ('mov', 'ins', 'dup', 'ext', 'zip1', 'zip2', 'uzp1', 'uzp2', 'trn1', 'trn2', 'rev64', 'movi', 'mvni', 'fmov')
WORK = set(TWO) | set(ONE) | set(CMP) | {'fmla', 'fmls', 'faddp', 'tbl', 'bsl', 'bit', 'bif', 'ext', 'zip1', 'zip2', 'uzp1', 'uzp2', 'trn1', 'trn2'}

class Op:
    __slots__ = ('pc', 'reads', 'writes', 'do', 'vector', 'calls')
    def __init__(self, pc, reads, writes, do, vector=False, calls=False):
        self.pc, self.reads, self.writes, self.do, self.vector, self.calls = pc, tuple(sorted(set(reads))), tuple(writes), do, vector, calls

class State:
    """One straight piece of code. out: the statements so far. scalar(r) -> None, or the name of the local that has lane 0 of register r (then
    memory doesn't have it, and the other lanes are 0)."""
    def __init__(self, names, scalar):
        self.names, self.scalar, self.out = names, scalar, []
        self.reg, self.dirty, self.mem, self.forms, self.origin = {}, set(), {}, {}, {}
        self.exprs, self.first = {}, {}
    def new(self, ctype, text, form):
        n = f'_l{self.names[0]}'; self.names[0] += 1
        self.out.append(f'const {ctype} {n} = {text};')
        k = ('v', n); self.forms[k] = {form: n}; self.first[k] = form
        return k
    def f(self, text):
        k = self.exprs.get(text)                        # (the same sum twice)
        if k is None: k = self.exprs[text] = self.new('float', text, 'f')
        return k
    def u(self, text): return self.new('uint32_t', text, 'u')
    def copy(self):
        n = State(self.names, self.scalar)
        n.reg, n.mem = {r: list(L) for r, L in self.reg.items()}, {r: list(L) for r, L in self.mem.items()}
        n.dirty, n.forms, n.origin, n.first = set(self.dirty), {k: dict(x) for k, x in self.forms.items()}, dict(self.origin), dict(self.first)
        return n
    def get(self, k, form):
        if k[0] == 'c':
            b = k[1]
            if form == 'r': return f'LN_TURN(0x{b:x}u)'
            if form == 'u': return f'0x{b:x}u'
            x = struct.unpack('<f', struct.pack('<I', b))[0]
            return f'ln_f(0x{b:x}u)' if b >> 23 & 255 == 255 else ('-' if b >> 31 else '') + abs(x).hex() + 'f'
        fs = self.forms[k]
        if form in fs: return fs[form]
        if not fs:                                      # still only in memory
            r, l = self.origin[k]
            n = self.new('uint32_t', f'LN_V({r}, {l})', 'r'); fs['r'] = self.forms.pop(n)['r']
            if form == 'r': return fs['r']
        if form == 'r': ty, t = 'uint32_t', f'LN_TURN({self.get(k, "u")})'
        elif form == 'u':
            ty = 'uint32_t'
            t = f'LN_TURN({fs["r"]})' if 'r' in fs else f'ln_u({fs["f"]})' if 'f' in fs else f'(uint32_t)-{fs["b"]}'
        else: ty, t = 'float', f'ln_f({self.get(k, "u")})'
        n = self.new(ty, t, form); fs[form] = self.forms.pop(n)[form]
        return fs[form]
    def lanes(self, r):
        if r not in self.reg:
            s = self.scalar(r)
            if s: self.reg[r] = [self.new('float', s, 'f'), ZERO, ZERO, ZERO]
            else:
                if r not in self.mem: self.mem[r] = [None] * 4
                L = []
                for l in range(4):
                    k = self.mem[r][l]
                    if k is None:
                        k = ('m', r, l, self.names[0]); self.names[0] += 1
                        self.forms[k] = {}; self.origin[k] = (r, l); self.mem[r][l] = k
                    L.append(k)
                self.reg[r] = L
        return self.reg[r]
    def put(self, r, L): self.reg[r] = (list(L) + [ZERO] * 4)[:4]; self.dirty.add(r)
    def keep(self, regs):
        """others write these registers in memory now: fetch what the rest still needs of them"""
        for r, L in sorted(self.reg.items()):
            for k in L:
                if r not in regs and k[0] == 'm' and not self.forms[k] and self.origin[k][0] in regs: self.get(k, 'r')
    def store(self, regs):
        """write these registers back, as far as memory doesn't have them"""
        regs = [r for r in sorted(regs) if r in self.dirty]
        if not regs: return
        for L in list(self.reg.values()):               # what is about to be overwritten, but still needed
            for k in L:
                if k[0] == 'm' and not self.forms[k]:
                    r, l = self.origin[k]
                    if r in regs and self.reg[r][l] != k: self.get(k, 'r')
        for r in regs:
            now = self.mem.get(r, [None] * 4)
            for l, k in enumerate(self.reg[r]):
                if now[l] == k: continue
                self.out.append(f'LN_V({r}, {l}) = {self.get(k, "r")};')
            self.mem[r] = list(self.reg[r]); self.dirty.discard(r)
    def forget(self, regs):
        """somebody else wrote these registers"""
        self.keep(set(regs))
        for r in regs: self.reg.pop(r, None); self.mem.pop(r, None); self.dirty.discard(r)
    def is_scalar(self, r): return r in self.reg and self.reg[r][1:] == [ZERO] * 3
    def computed(self, r):
        """lane 0 came out of a calculation: it can go through a float register and stay the same"""
        return self.first.get(self.reg[r][0]) == 'f'
    def logic(self, op, a, b, m=None):
        if op in ('mvn', 'not'): op, b = 'eor', ONES
        if op in ('bic', 'orn'): b = self.logic('eor', b, ONES); op = 'and' if op == 'bic' else 'orr'
        if op == 'sel':                                 # m ? a : b
            if m[0] == 'c':
                if m == ONES: return a
                if m == ZERO: return b
            elif 'b' in self.forms[m]:
                if a == b: return a
                fl = all(k[0] == 'c' or 'f' in self.forms[k] for k in (a, b)) and any(k[0] != 'c' for k in (a, b))
                w = 'f' if fl else 'r' if all(k[0] == 'c' or 'r' in self.forms[k] or not self.forms[k] for k in (a, b)) else 'u'
                x, y = self.get(a, w), self.get(b, w)
                return self.new('float' if fl else 'uint32_t', f'({self.forms[m]["b"]} ? {x} : {y})', w)
            return self.logic('orr', self.logic('and', a, m), self.logic('and', b, self.logic('eor', m, ONES)))
        for x, y in ((a, b), (b, a)):
            if x == ZERO: return ZERO if op == 'and' else y
            if x == ONES and op != 'eor': return y if op == 'and' else ONES
        if a == b and op != 'eor': return a
        if a[0] == b[0] == 'c': return 'c', {'and': a[1] & b[1], 'orr': a[1] | b[1], 'eor': a[1] ^ b[1]}[op]
        fs = [self.forms[k] for k in (a, b) if k[0] != 'c']
        if all('b' in x for x in fs):
            if len(fs) == 2: return self.new('int', f'({self.forms[a]["b"]} {dict([("and", "&"), ("orr", "|"), ("eor", "^")])[op]} {self.forms[b]["b"]})', 'b')
            if op == 'eor' and ONES in (a, b): return self.new('int', f'!{fs[0]["b"]}', 'b')
        w = 'r' if all('r' in x or not x for x in fs) else 'u'
        x, y = self.get(a, w), self.get(b, w)
        return self.new('uint32_t', f'({x} {dict([("and", "&"), ("orr", "|"), ("eor", "^")])[op]} {y})', w)

def neg(yes, x): return f'ln_neg({x})' if yes else x
def bits_of(x): return struct.unpack('<I', struct.pack('<f', x))[0]

def decode(w, pc, code, const, moves):
    """-> Op or None. code: what the ordinary way makes of it; const: the bytes if this is a load of a constant; moves: from shuffles.py"""
    i = next(_md.disasm(w.to_bytes(4, 'little'), pc), None)
    if not i or not re.search(r'\b[vqdsbh]\d+\b', i.op_str): return None
    mn, s, code = i.mnemonic, i.op_str, code.strip()
    # memory
    if '_ld' in code and mn.startswith('ld'):
        if const:
            t = _s.match(s); L = [('c', u) for u in struct.unpack(f'<{len(const) // 4}I', const)]
            return Op(pc, (), (int(t[2]),), lambda st: st.put(int(t[2]), L))
        l = _ld.findall(code)
        if l and code.count('turbo_v_') == len(l):
            def load(st):
                pre, k, text = [], [], code
                for z, r, ea in l:
                    n = [f'_l{st.names[0] + j}' for j in range(1 << int(z) - 2)]; st.names[0] += len(n); pre += n; k.append((int(r), n))
                    text = text.replace(f'turbo_v_ld_m(c, mem, {z}, {r}, {ea});', ' '.join(f'{x} = LN_M({ea}, {4 * j});' for j, x in enumerate(n)), 1)
                st.out.append(f'uint32_t {", ".join(pre)}; {text}')
                for r, n in k:
                    for x in n: st.forms['v', x] = {'r': x}
                    st.put(r, [('v', x) for x in n])
            return Op(pc, (), [int(r) for _, r, _ in l], load)
        l = _ld1.search(code) or _ld1r.search(code)
        if l and code.count('turbo_v_') == 1:
            one = 'ld1_m' in l[0]
            r = int(l[2] if one else l[1])
            def load1(st):
                x = f'_l{st.names[0]}'; st.names[0] += 1
                L = list(st.lanes(r)) if one else None
                st.out.append(f'uint32_t {x}; {code.replace(l[0], f"{x} = LN_M(ea, 0);")}'); st.forms['v', x] = {'r': x}
                if one: L[int(l[1])] = ('v', x)
                else: L = [('v', x)] * (4 if l[2] == '1' else 2)
                st.put(r, L)
            return Op(pc, (r,) if one else (), (r,), load1)
        return None
    if '_st' in code and mn.startswith('st'):
        l = _st.findall(code)
        if l and code.count('turbo_v_') == len(l):
            def store(st):
                text = code
                for z, r, ea in l:
                    n = [st.get(k, 'r') for k in st.lanes(int(r))[:1 << int(z) - 2]]
                    text = text.replace(f'turbo_v_st_m(c, mem, {z}, {r}, {ea});', ' '.join(f'LN_M({ea}, {4 * j}) = {x};' for j, x in enumerate(n)), 1)
                st.out.append(text)
            return Op(pc, [int(r) for _, r, _ in l], (), store)
        l = _st1.search(code)
        if l: return Op(pc, (int(l[2]),), (), lambda st: st.out.append(code.replace(l[0], f'LN_M(ea, 0) = {st.get(st.lanes(int(l[2]))[int(l[1])], "r")};')) )
        l = _st2.search(code)
        if l:
            a, b = int(l[1]), int(l[2])
            def store2(st):
                n = [st.get(st.lanes(r)[j], 'r') for j in (0, 1) for r in (a, b)]
                st.out.append(code.replace(l[0], ' '.join(f'LN_M(ea, {4 * j}) = {x};' for j, x in enumerate(n))))
            return Op(pc, (a, b), (), store2)
        return None
    if w >> 25 & 7 != 7: return None
    # numbers from and to the other registers
    l = _get.findall(code)
    if code.startswith('c->x[') and l and code.count('c->v') == len(l) == 1:
        r, j = int(l[0][0]), int(l[0][1])
        return Op(pc, (r,), (), lambda st: st.out.append(code.replace(f'v_get32(&c->v[{r}], {j})', st.get(st.lanes(r)[j], 'u'))))
    l = _set.match(code)
    if l and 'c->v' not in l[2]:
        r, n = int(l[1]), re.fullmatch(r'0x([0-9a-f]+)u|0u', l[2])
        return Op(pc, (), (r,), lambda st: st.put(r, [('c', int(n[1] or '0', 16)) if n else st.u(l[2])]))
    l = _from.match(code)
    if l:                                               # (not State.f: the same words can mean another number later)
        d, x = int(l[1]), f'(float)({"uint32_t" if l[3] == "1" else "int32_t"})({l[2]})'
        return Op(pc, (), (d,), lambda st: st.put(d, [st.new('float', x, 'f')]))
    l = _set64.match(code)
    if l and 'c->v' not in l[2]:
        r = int(l[1])
        def set64(st):
            if re.fullmatch(r'0(x0)?u?(ll)?', l[2]): st.put(r, []); return
            n = f'_l{st.names[0]}'; st.names[0] += 1
            st.out.append(f'const uint64_t {n} = {l[2]};')
            st.put(r, [st.u(f'(uint32_t){n}'), st.u(f'(uint32_t)({n} >> 32)')])
        return Op(pc, (), (r,), set64)
    l = _dup.match(code)
    if l: return Op(pc, (), (int(l[1]),), lambda st: st.put(int(l[1]), [st.u(l[2])] * (4 if l[3] == '1' else 2)))
    if 'c->x' in code or 'c->sp' in code: return None
    # the rest: by its text
    if mn == 'tbl':
        d = int(_v.match(s)[1])
        if pc not in moves: return None
        m = moves[pc][2]
        return Op(pc, {k >> 2 for k in m}, (d,), lambda st: st.put(d, [st.lanes(k >> 2)[k & 3] for k in m]), True)
    p = s.split(', ')
    ro = [_v.fullmatch(x) or _s.fullmatch(x) for x in p]
    if not ro[0]: return None
    vec = ro[0].re is _v
    if vec and ro[0][4] is None:                        # a whole vector: how many lanes
        n, size = int(ro[0][2]), ro[0][3]
        q = 4 if n * {'b': 1, 'h': 2, 's': 4, 'd': 8}[size] == 16 else 2
    elif vec: q, size = 0, ro[0][3]                     # one lane of a vector
    else: q, size = 1, ro[0][1]
    d = int(ro[0][1] if vec else ro[0][2])
    reg = lambda k: int(ro[k][1] if ro[k].re is _v else ro[k][2])
    def lane(st, k, j):                                 # lane j of operand k
        L = st.lanes(reg(k))
        return L[int(ro[k][4])] if ro[k].re is _v and ro[k][4] is not None else L[j]
    def simple(srcs, each, extra=(), work=True, calls=False):
        if any(ro[k] is None for k in srcs): return None
        return Op(pc, [reg(k) for k in srcs] + list(extra), (d,), lambda st: st.put(d, [each(st, j) for j in range(q)]), work and q > 1, calls)
    F = lambda st, k, j: st.get(lane(st, k, j), 'f')
    if mn in ('mov', 'ins', 'dup') and len(p) == 2 and ro[1]:
        if size == 'h' or size == 'b' and q == 1 or not vec and size != 's': return None
        if q == 0:                                      # one lane, or two
            a, b = int(ro[0][4]), ro[1]
            if b.re is not _v or b[4] is None or size not in 'sd' or b[3] != size: return None
            b = int(b[4])
            def ins(st):
                L = list(st.lanes(d)); f = list(st.lanes(reg(1)))
                if size == 's': L[a] = f[b]
                else: L[2 * a:2 * a + 2] = f[2 * b:2 * b + 2]
                st.put(d, L)
            return Op(pc, (d, reg(1)), (d,), ins, True)
        if ro[1].re is _v and ro[1][4] is not None and size == 'd':
            b = int(ro[1][4]); return simple([1], lambda st, j: st.lanes(reg(1))[2 * b + (j & 1)], work=False)
        if vec and ro[1].re is _v and ro[1][4] is not None and size != 's': return None
        return simple([1], lambda st, j: lane(st, 1, j), work=False)
    if mn == 'fmov' and len(p) == 2:
        if p[1].startswith('#'):
            if size != 's': return None
            b = ('c', bits_of(float(p[1][1:]))); return Op(pc, (), (d,), lambda st: st.put(d, [b] * q))
        return simple([1], lambda st, j: lane(st, 1, j)) if ro[1] and size == 's' else None
    if mn in ('movi', 'mvni'):
        l = re.fullmatch(r'turbo_v_modimm\(c, (\d), ([01]), (\d+), 0x([0-9a-f]+)ull\);', code)
        if not l or l[1] != '0': return None
        b = int(l[4], 16)
        return Op(pc, (), (d,), lambda st: st.put(d, [('c', b >> 32 * (j & 1) & 0xFFFFFFFF) for j in range(4 if l[2] == '1' else 2)]))
    if not all(ro[1:]) and mn not in ('ext',) and not (mn in CMP and p[-1] in ('#0.0', '#0')): return None
    if mn in ('ext', 'zip1', 'zip2', 'uzp1', 'uzp2', 'trn1', 'trn2') and vec:
        if mn == 'ext':
            at = int(p[3][1:], 0)
            if at & 3: return None
            pick = lambda a, b: (a[:q] + b[:q])[at // 4:at // 4 + q]
        elif size == 's' and q == 4:
            k = int(mn[3]) - 1
            pick = {'zip': lambda a, b: [a[2 * k], b[2 * k], a[2 * k + 1], b[2 * k + 1]], 'uzp': lambda a, b: [a[k], a[k + 2], b[k], b[k + 2]], 'trn': lambda a, b: [a[k], b[k], a[k + 2], b[k + 2]]}[mn[:3]]
        elif size == 's': k = int(mn[3]) - 1; pick = lambda a, b: [a[k], b[k]]
        elif size == 'd': k = int(mn[3]) - 1; pick = lambda a, b: a[2 * k:2 * k + 2] + b[2 * k:2 * k + 2]
        else: return None
        return Op(pc, (reg(1), reg(2)), (d,), lambda st: st.put(d, pick(list(st.lanes(reg(1))), list(st.lanes(reg(2))))), True)
    if mn == 'rev64' and size == 's': return simple([1], lambda st, j: lane(st, 1, j ^ 1))
    if mn in LOGIC and vec and size == 'b':
        if mn in ('mvn', 'not'): return simple([1], lambda st, j: st.logic('mvn', lane(st, 1, j), None))
        if mn == 'bsl': return simple([1, 2], lambda st, j: st.logic('sel', lane(st, 1, j), lane(st, 2, j), lane(st, 0, j)), [d])
        if mn in ('bit', 'bif'): return simple([1, 2], lambda st, j: st.logic('sel', *((lane(st, 1, j), lane(st, 0, j)) if mn == 'bit' else (lane(st, 0, j), lane(st, 1, j))), lane(st, 2, j)), [d])
        return simple([1, 2], lambda st, j: st.logic(mn, lane(st, 1, j), lane(st, 2, j)))
    if size != 's' or q == 0: return None
    if mn in TWO and len(p) == 3: return simple([1, 2], lambda st, j: st.f(TWO[mn].format(a=F(st, 1, j), b=F(st, 2, j))))
    if mn in ONE and len(p) == 2: return simple([1], lambda st, j: st.f(ONE[mn].format(a=F(st, 1, j))), calls=mn in ('fsqrt', 'frsqrte', 'frecpe'))
    if mn in ('fmla', 'fmls'):
        return simple([1, 2], lambda st, j: st.f(f'__builtin_fmaf({neg(mn == "fmls", F(st, 1, j))}, {F(st, 2, j)}, {F(st, 0, j)})'), [d])
    if mn in ('fmadd', 'fmsub', 'fnmadd', 'fnmsub'):
        return simple([1, 2, 3], lambda st, j: st.f(f'__builtin_fmaf({neg(mn in ("fmsub", "fnmadd"), F(st, 1, j))}, {F(st, 2, j)}, {neg(mn in ("fnmadd", "fnmsub"), F(st, 3, j))})'))
    if mn in CMP and vec:
        z = p[2] in ('#0.0', '#0')
        return simple([1] if z else [1, 2], lambda st, j: st.new('int', f'({F(st, 1, j)} {CMP[mn]} {"0.0f" if z else F(st, 2, j)})', 'b'))
    if mn == 'faddp':
        if len(p) == 2: return Op(pc, (reg(1),), (d,), lambda st: st.put(d, [st.f('({} + {})'.format(*(st.get(k, 'f') for k in st.lanes(reg(1))[:2])))]), True)
        def pair(st):
            a = st.lanes(reg(1))[:q] + st.lanes(reg(2))[:q]
            st.put(d, [st.f(f'({st.get(a[j], "f")} + {st.get(a[j + 1], "f")})') for j in range(0, 2 * q, 2)])
        return Op(pc, (reg(1), reg(2)), (d,), pair, True)
    if mn in ('scvtf', 'ucvtf') and len(p) == 2:
        return simple([1], lambda st, j: st.f(f'(float)({"int32_t" if mn[0] == "s" else "uint32_t"}){st.get(lane(st, 1, j), "u")}'))
    if mn in ('fcvtzs', 'fcvtzu') and len(p) == 2:
        return simple([1], lambda st, j: st.u(f'ln_to{"s" if mn[-1] == "s" else "u"}({F(st, 1, j)})'))
    return None

def plan(word, code, blocks, read, moves, skip, written, least=3):
    """-> ({pc: Op}, {numbers of the blocks done this way}). code(pc) -> the ordinary statement or None; '' for a branch; skip: {pc: (_, the x register it writes, ...)};
    written(statement) -> the x registers it writes"""
    ops, chosen = {}, set()
    for n, pcs in enumerate(blocks):
        X, mine, score = {}, {}, 0
        if sum(word(p) >> 25 & 7 == 7 for p in pcs) < least: continue
        for pc in pcs:
            w = word(pc); t = code(pc)
            if w & 0x9F000000 == 0x90000000:
                a = (w >> 5 & 0x7FFFF) << 2 | w >> 29 & 3; a -= (a >> 20) << 21; X[w & 31] = (pc & ~0xFFF) + (a << 12); continue
            const = None
            if w & 0x3F400000 == 0x3D400000 and (w >> 5 & 31) in X:             # ldr s, d, q from a page + offset
                z = {0x80000000: 2, 0xC0000000: 3, 0: 4 if w >> 23 & 1 else 0}.get(w & 0xC0000000, 0) if not (w >> 23 & 1 and w >> 30) else 0
                if z: const = read(X[w >> 5 & 31] + ((w >> 10 & 0xFFF) << z), 1 << z)
            if pc in skip: X.pop(skip[pc][1], None); continue
            if t is None: X.clear(); continue
            if not t: continue
            for r in written(t): X.pop(r, None)
            o = decode(w, pc, t, const, moves)
            if o: mine[pc] = o; score += o.vector
        if score >= least: ops.update(mine); chosen.add(n)
    return ops, chosen
