"""Table look-ups (TBL) whose table of places is a constant. Rotations and matrices in the game shuffle their numbers this way.
find(word, blocks, read, before) -> (moves, loads): moves[pc] = (register the places are in, pc of its load, for each 32-bit word: register * 4 + word) for each
TBL that only moves whole 32-bit words; loads = {pc: register} of the loads of places that nothing needs any more then.
word(pc) -> the instruction; blocks: lists of pcs, each run from its start to its end; read(address, size) -> bytes if that is read-only data, else None.
before: for each block the numbers of all the blocks that can come right before it (None: not known). Anything that isn't understood forgets what was known.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import re, struct
import capstone

VREG = re.compile(r'\b[vqdshb](\d+)\b')
XREG = re.compile(r'\b[xw](\d+)\b')
TBL = re.compile(r'v(\d+)\.(8|16)b, \{([^}]*)\}, v(\d+)\.\2b')
LOAD = re.compile(r'([dq])(\d+), \[x(\d+)(?:, #(0x[0-9a-f]+|\d+))?\]')
ALL = re.compile(r'(v\d+\.(16b|8b|4s|2s|2d|4h|8h)|[qds]\d+),')
# (instructions that write all of their first register without having read it)
WHOLE = {'fmul', 'fadd', 'fsub', 'fneg', 'fabs', 'fdiv', 'and', 'mov', 'ext', 'dup', 'fmov', 'movi', 'zip1', 'zip2', 'uzp1', 'uzp2', 'trn1', 'trn2', 'rev64', 'faddp', 'fmin', 'fmax',
         'fminnm', 'fmaxnm', 'fsqrt', 'frsqrte', 'frsqrts', 'frecpe', 'frecps', 'scvtf', 'ucvtf', 'fmadd', 'fmsub', 'fnmul', 'fnmsub', 'fnmadd', 'fcsel', 'eor', 'fcvtzs', 'fcvtzu'}
_md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
_md.skipdata = True

def find(word, blocks, read, before=None):
    ws = [[word(p) for p in pcs] for pcs in blocks]
    if not any(w & 0xBFE08C00 == 0x0E000000 for b in ws for w in b): return {}, {}
    if not before: return _find(blocks, ws, read, [{} for _ in blocks])[:2]
    out = [None] * len(blocks)                          # register -> bytes at the end of each block; None: not been there yet
    for _ in range(50):
        into = []
        for n, pre in enumerate(before):
            o = [out[p] for p in pre if out[p] is not None]
            into.append({} if not pre or n == 0 else {r: b for r, b in o[0].items() if all(x.get(r) == b for x in o)} if o else None)
        moves, loads, now = _find(blocks, ws, read, into)
        if now == out: return moves, loads
        out = now
    return _find(blocks, ws, read, [{} for _ in blocks])[:2]

def _find(blocks, words, read, into):
    moves, loads, out = {}, {}, []
    for pcs, ws, known in zip(blocks, words, into):
        if known is None: out.append(None); continue
        if not any(w >> 25 & 7 == 7 or w >> 25 & 5 == 4 and w >> 26 & 1 for w in ws) and not any(w >> 26 == 37 or w & 0xFFFFFC1F == 0xD63F0000 for w in ws): out.append(known); continue
        X, V = {}, {r: [b, None, False, 0] for r, b in known.items()}                                   # x register -> address; v register -> [bytes, pc of its load, only ever used for places?, uses]
        def gone(v, sure):                              # what V knew of v ends here; sure: nobody can read it any more
            k = V.pop(v, None)
            if k and sure and k[2] and k[3]: loads[k[1]] = v
        for pc, w in zip(pcs, ws):
            i = next(_md.disasm(w.to_bytes(4, 'little'), pc), None)
            op, s = (i.mnemonic, i.op_str) if i else ('?', '')
            if op in ('bl', 'blr', 'ret'):
                for v in list(V): gone(v, not 8 <= v < 16)  # (places are never an argument or a result; v8 to v15 outlive a call)
                X.clear()
                continue
            if op[0] == 'b' and op[:2] in ('b', 'br', 'b.') or op in ('cbz', 'cbnz', 'tbz', 'tbnz', '?', 'svc', 'brk') or op[0] == '.':
                X.clear()
                if op[0] not in 'bct': V.clear()
                for k in V.values(): k[2] = False          # (somebody else may use it there)
                continue
            t = TBL.fullmatch(s) if op == 'tbl' else None
            if t:
                d, table, x = int(t[1]), [int(k) for k in re.findall(r'v(\d+)\.16b', t[3])], int(t[4])
                k = V.get(x)
                if k:
                    n = 4 if t[2] == '16' else 2
                    r = [(u - 0x03020100) & 0xFFFFFFFF for u in struct.unpack_from(f'<{n}I', k[0] + bytes(8))]
                    k[3] += 1
                    if n * 4 <= len(k[0]) and all((u & 255) * 0x01010101 == u and not u & 3 and (u & 255) < 16 * len(table) for u in r):
                        moves[pc] = (x, k[1], tuple(table[(u & 255) >> 4] * 4 + ((u & 15) >> 2) for u in r))
                    else: k[2] = False
                for v in table: V.pop(v, None)
                gone(d, True)
                continue
            l = LOAD.fullmatch(s) if op == 'ldr' else None
            if l:
                v, b = int(l[2]), int(l[3])
                gone(v, True)
                c = read(X[b] + int(l[4] or '0', 0), 8 if l[1] == 'd' else 16) if b in X else None
                if c: V[v] = [c, pc, True, 0]
                continue
            if op == 'adrp':
                a, to = s.split(', #')
                X[int(a[1:])] = int(to, 16)
                continue
            regs = [int(n) for n in VREG.findall(s)]
            for n, v in enumerate(regs):
                if n == 0 and op in WHOLE and ALL.match(s) and v not in regs[1:]: gone(v, True)
                else: V.pop(v, None)
            for v in XREG.findall(s): X.pop(int(v), None)
        out.append({r: k[0] for r, k in V.items()})
    return moves, loads, out
