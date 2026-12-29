"""The game's compute shaders as C, to run on the processor (the Wii U's graphics chip has none).
    compute.py <build/m6> [out.c]          from glsl/c*.comp (convert.py); default <build/m6>/compute/compute_shaders.c
The result is translated game code: it stays in the ignored build folder. Shaders written by hand instead (draw_wiiu.c) are left out.
Anything in a shader that isn't known here stops the script. Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import json, re, struct, sys
from pathlib import Path
HAND = {'b16e97427f226219',                                # lamps.h
        'ef7e258718c60bcf'}                                # not done yet: it reads a 3D texture. One effect of an enemy; the game goes on, its particles stay put
KNOWN = {'if', '__builtin_isnan', 'for', 'switch', 'while', 'case', 'return', 'as_u', 'as_f', 'cs_int', 'cs_umin', 'cs_umax', 'fmin_', 'fmax_', 'saturate', 'inversesqrt', 'exp2_', 'log2f', 'fabsf',
         'sinf', 'cosf', 'sqrtf', 'floorf', 'ceilf', 'truncf', '__builtin_fmaf', 'GMR', 'GMW', 'cs_unsigned', 'cs_block', 'cbr1', 'uint64_t', 'cs_uint', 'int', 'float', 'bool'}
def convert(name, text, local, table):
    b = text[text.index('void main() {') + len('void main() {'):text.rindex('}')]
    b = re.sub(r'\b(0x[0-9a-fA-F]+|\d+)ul\b', r'\1ull', b)
    b = re.sub(r'(?m)^\s*uint fw = .*\n', '', b)            # (ZLAA's shortcut to memory that is used a lot)
    b = re.sub(r'fw != 0xFFFFFFFFu \? gfast_\.w\[[^\]]*\] : ok', 'ok', b); b = re.sub(r'if \(fw != 0xFFFFFFFFu\) gfast_\.w\[[^;]*; else if \(ok\)', 'if (ok)', b)
    b = re.sub(r'uint\(int\(clamp\(trunc\((as_f\(\w+\))\), -2147483648\.0f, 2147483520\.0f\)\)\)', r'(cs_uint)cs_int(\1)', b)
    b = re.sub(r'uint\(clamp\(trunc\((as_f\(\w+\))\), 0\.0f, 4294967040\.0f\)\)', r'cs_unsigned(\1)', b)
    b = re.sub(r'\bcbr\(cb1, ', 'cbr1(', b)
    b = re.sub(r'\bcb0\[(\d+)\]\[(\d)\]', r'in->first[\1][\2]', b)
    b = re.sub(r'\bcb([3-9]|1[0-6])\[(\d+)\]\[(\d)\]', lambda m: f'cs_block(in, {int(m[1]) - 3}, {int(m[2]) * 16 + int(m[3]) * 4})', b)
    for a, z in (('gl_WorkGroupID.x', 'x'), ('gl_WorkGroupID.y', 'y'), ('gl_WorkGroupID.z', 'z'), ('gl_LocalInvocationID.x', 'lx'), ('gl_LocalInvocationID.y', 'ly'), ('gl_LocalInvocationID.z', 'lz')): b = b.replace(a, z)
    for a, z in dict(fma='__builtin_fmaf', isnan='__builtin_isnan', abs='fabsf', sin='sinf', cos='cosf', sqrt='sqrtf', floor='floorf', ceil='ceilf', trunc='truncf', log2='log2f', exp2='exp2_', min='cs_umin', max='cs_umax',
                     fmin='fmin_', fmax='fmax_').items(): b = re.sub(rf'\b{a}\(', z + '(', b)
    if re.search(r'cs_u(min|max)\((?!\w+, 0x[0-9a-f]+u\))', b): raise SystemExit(f'{name}: min or max of something else than whole numbers')
    b = re.sub(r'\b(uint64_t|uint|int|float)\(', r'(\1)(', b); b = re.sub(r'\buint\b', 'cs_uint', b)
    left = set(re.findall(r'\b([A-Za-z_]\w*)\s*\(', b)) - KNOWN; left |= set(re.findall(r'\b(gl_\w+|cb\d+|gfast_|gmap|uvec\w|vec\w|atomic\w+|GM(?:AND|OR|CAS)|barrier|shared)\b', b))
    if left: raise SystemExit(f'{name}: not known here: {sorted(left)}')
    words = struct.unpack(f'<{len(table) // 4}I', table)
    out = f'static const cs_uint {name}_table[] = {{ {", ".join(f"0x{w:x}u" for w in words) or "0"} }};\n'
    out += f'static inline void {name}_one(const ComputeIn *in, cs_uint x, cs_uint y, cs_uint z, cs_uint lx, cs_uint ly, cs_uint lz) {{\n'
    out += f'#define cbr1(at) {name}_table[cs_umin((at) >> 2, {max(len(words), 1) - 1})]\n{b}\n#undef cbr1\n}}\n'
    X, Y, Z = local
    return out + f'static void {name}(const ComputeIn *in, cs_uint x, cs_uint y, cs_uint z) {{\n    for (cs_uint lz = 0; lz < {Z}; lz++) for (cs_uint ly = 0; ly < {Y}; ly++) for (cs_uint lx = 0; lx < {X}; lx++) {name}_one(in, x, y, z, lx, ly, lz);\n}}\n\n'
def table(O, meta):
    b = Path(meta['bin']); b = (O.parent.parent / b if not b.exists() else b).read_bytes(); return b[meta['const_offset']:meta['size']]
def main():
    O = Path(sys.argv[1]).resolve(); to = Path(sys.argv[2]) if len(sys.argv) > 2 else O / 'compute/compute_shaders.c'; to.parent.mkdir(parents=True, exist_ok=True)
    out, rows = '// Made by tools/m6/compute.py from the game: never share it.\n#include "compute.h"\n#pragma GCC diagnostic ignored "-Wunused-variable"\n#pragma GCC diagnostic ignored "-Wunused-but-set-variable"\n' \
        '#define GMR(i) cs_ld(in->mem + ((i) << 2))\n#define GMW(i, v) cs_st((uint8_t *)in->mem + ((i) << 2), v)\n\n', []
    for p in json.loads((O / 'pairs.json').read_text()):
        if p['type'] != 'C' or p['vs'] in HAND: continue
        text = (O / f'glsl/{p["id"]}.comp').read_text(encoding='utf-8'); t = table(O, p['cs_meta'])
        out += convert(p['id'], text, p['local'], t); rows.append(f'    {{ 0x{p["vs"]}ull, {p["id"]} }},\n')
    out += f'const ComputeEntry compute_table[] = {{\n{"".join(rows)}    {{ 0, 0 }}\n}};\nconst int compute_count = {len(rows)};\n'
    to.write_text(out, encoding='utf-8', newline='\n'); print(f'{len(rows)} compute shaders as C: {to.name}, {len(out) // 1024} KiB')
if __name__ == '__main__': main()
