"""Do the game's compute shaders give the same as C (tools/m6/compute.py) as they do as written? The shader is run as C++ next to the C version,
with random memory. Then with mistakes put into the C, one at a time: how many of those are noticed.
    test_compute.py <build/m6>       makes build/m6/compute/test/; run.sh there builds and runs it (in WSL, needs GLM)
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import json, random, re, sys
from pathlib import Path
R = Path(__file__).resolve().parents[1]; sys.path.insert(0, str(R / 'tools/m6')); import compute as C
O = Path(sys.argv[1]).resolve(); D = O / 'compute/test'; D.mkdir(parents=True, exist_ok=True)
SHIM = r'''
#include <glm/glm.hpp>
#include <initializer_list>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
using namespace glm;
extern "C" { typedef struct { const uint8_t *mem; uint32_t first[64][4]; const uint8_t *block[14]; uint32_t size[14]; } ComputeIn;
  typedef struct { uint64_t hash; void (*run)(const ComputeIn *, uint32_t, uint32_t, uint32_t); } ComputeEntry; extern const ComputeEntry compute_table[]; extern const int compute_count; }
#define fma __builtin_fmaf
#define cos cosf
#define sin sinf
#define sqrt sqrtf
#define abs fabsf
#define log2 log2f
#define exp2 exp2f
#define trunc truncf
static uint as_u(uint x) { return x; } static uint as_u(float x) { return floatBitsToUint(x); } static float as_f(uint x) { return uintBitsToFloat(x); }
static float inversesqrt(float x) { return 1.0f / sqrtf(x); }
enum { WORDS = 0x100000 / 4 };
static uint gm[WORDS], start[WORDS], other[WORDS]; static uvec4 cb0[64], cb3[16]; static uvec3 gl_WorkGroupID, gl_LocalInvocationID; struct { uint w[4]; } gfast_;
#define GMR(i) gm[i]
#define GMW(i, v) gm[i] = (v)
static uint gfind(uint) { return 0xFFFFFFFFu; }
#define cbr(cb, off) cb[glm::min((off) >> 4, 1023u)][((off) >> 2) & 3u]
'''
MAIN = r'''
static float U(float a, float b) { return a + (b - a) * (float)(rand() / (RAND_MAX + 1.0)); }
typedef void Game(); struct Shader { const char *name; Game *run; int size; }; static const Shader S[] = { SHADERS };
int main() {
    int fail = 0;
    for (int k = 0; k < compute_count; k++) {
        long changed = 0, bad = 0, odd = 0;
        for (int round = 0; round < 400; round++) {
            for (int i = 0; i < WORDS; i++) gm[i] = as_u(rand() % 9 == 0 ? 0.0f : rand() % 3 ? U(-4, 4) : U(0, 60));
            memset(cb0, 0, sizeof cb0); static ComputeIn in; memset(&in, 0, sizeof in); in.mem = (uint8_t *)gm; in.block[0] = (uint8_t *)cb3; in.size[0] = sizeof cb3;
            for (int n = 33; n < 64; n++) cb0[n] = uvec4((n - 32) * 0x8000 - 0x7000, 1, 0x7000, 0);
            for (int n = 33; n < 49; n++) for (int f : { 84, 88, 80 }) if (rand() % 2) gm[cb0[n][0] / 4 + f / 4] = rand() << 8 | rand() % 4096;     // (flags)
            for (int n = 33; n < 49; n++) if (rand() % 4) gm[cb0[n][0] / 4 + 48] = as_u((float)(rand() % 5));                                     // (which kind of floor)
            for (int n = 33; n < 49; n++) if (rand() % 4) gm[cb0[n][0] / 4 + 9] = as_u((float)(rand() % 140));                                    // (how many)
            for (int f = 12; f < 16; f++) if (rand() % 4) gm[cb0[41][0] / 4 + f] = as_u((float)(rand() % 2));                                       // (its switches)
            if (rand() % 2) gm[cb0[40][0] / 4 + 8] = as_u(U(0, 4)); if (rand() % 2) gm[cb0[40][0] / 4 + 9] = as_u(128.0f);                             // (time; how many)
            for (int c = 0; c < 4; c++) cb3[0][c] = c == 0 ? 1 + rand() % 200 : c == 1 ? rand() % 5 : rand() % 6;
            memcpy(in.first, cb0, sizeof cb0); memcpy(start, gm, sizeof gm);
            uint w = rand() % 3;
            for (uint l = 0; l < (uint)S[k].size; l++) { gl_WorkGroupID = uvec3(w, 0, 0); gl_LocalInvocationID = uvec3(l, 0, 0); S[k].run(); }
            memcpy(other, gm, sizeof gm); memcpy(gm, start, sizeof gm); compute_table[k].run(&in, w, 0, 0);
            for (int i = 0; i < WORDS; i++) { changed += other[i] != start[i]; if (other[i] != gm[i]) { if (as_f(other[i]) != as_f(other[i]) && as_f(gm[i]) != as_f(gm[i])) odd++; else bad++; } }
        }
        printf("%s: %ld words written, %ld different (%ld not a number in both)\n", S[k].name, changed, bad, odd); fail |= bad || changed < 1000;
    }
    return fail;
}
'''
text, names = SHIM, []
for p in json.loads((O / 'pairs.json').read_text()):
    if p['type'] != 'C' or p['vs'] in C.HAND: continue
    t = (O / f'glsl/{p["id"]}.comp').read_text(encoding='utf-8'); w = C.table(O, p['cs_meta']); w += b'\0' * (-len(w) % 16)
    b = re.sub(r'\b(0x[0-9a-fA-F]+|\d+)ul\b', r'\1ull', t[t.index('void main() {'):]).replace('void main() {', f'static void {p["id"]}() {{')
    b = re.sub(r'\bmin\(', 'glm::min(', re.sub(r'\bmax\(', 'glm::max(', b)); b = re.sub(r'\bcbr\(cb1, \((\w+)\) \+ (\w+)\)', rf'{p["id"]}_t[glm::min(((\1) + \2) >> 2, (uint)(sizeof {p["id"]}_t / 4 - 1))]', b)
    import struct; text += f'static const uint {p["id"]}_t[] = {{ {", ".join(str(x) + "u" for x in struct.unpack(f"<{len(w) // 4}I", w)) or "0"} }};\n' + b + '\n'
    names.append(f'{{ "{p["id"]}", {p["id"]}, {p["local"][0]} }}')
(D / 'game.cpp').write_text(text + MAIN.replace('SHADERS', ', '.join(names)), newline='\n')
good = (O / 'compute/compute_shaders.c').read_text(encoding='utf-8'); (D / 'c0.c').write_text(good, newline='\n'); random.seed(5); made = 0
for a, z in [(r'__builtin_fmaf\(as_f\((\w+)\), ', r'__builtin_fmaf(-as_f(\1), '), (r'GMW\(\(cs_uint\)\(ga >> 2\) \+ 1u', 'GMW((cs_uint)(ga >> 2) + 2u'), (r'cmp = \(as_f\((\w+)\) < ', r'cmp = (as_f(\1) > '),
             (r' \+ as_f\(', ' - as_f('), (r'sinf\(', 'cosf('), (r'>= \(int\)\(cs_block', '> (int)(cs_block'), (r'\* as_f\((\w+)\)\)\);', r'* 1.01f * as_f(\1)));')]:
    for _ in range(4):
        m = random.choice(list(re.finditer(a, good))); made += 1; (D / f'c{made}.c').write_text(good[:m.start()] + re.sub(a, z, m[0]) + good[m.end():], newline='\n')
(D / 'run.sh').write_text(f'''cd "$(dirname "$0")"; G="$PWD/../../glm/usr/include"; I=../../../../runtime/la/nvn
g++ -O1 -mfma -w -I$G -c game.cpp -o game.o || exit 1
one() {{ gcc -O1 -mfma -w -I$1 -c c$2.c -o c$2.o && g++ game.o c$2.o -o t$2 -lm && ./t$2 > r$2.txt; echo $? > e$2.txt; }}; export -f one
seq 0 {made} | xargs -P 12 -I@ bash -c "one $I @"
cat r0.txt; [ "$(cat e0.txt)" = 0 ] && echo SAME || echo DIFFERENT; n=0; for i in $(seq 1 {made}); do if [ "$(cat e$i.txt)" = 0 ]; then echo "mistake $i not noticed"; else n=$((n+1)); fi; done; echo "$n of {made} mistakes noticed"
''', newline='\n')
