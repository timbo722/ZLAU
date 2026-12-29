"""Does tools/m6/halves.py leave what the shaders calculate alone? Every shader with packed numbers is run as C++, before and after, with the
same random inputs, and every value that goes into a whole register on the way is compared too, not only the colour that comes out (that one hides
a lot: with only that, most of the --spoil mistakes went unnoticed). For this test the numbers that are no longer packed are still rounded to half size, so the results must be the same bits.
    test_halves.py <build/m6> [--take300] [--spoil0.5]       makes build/m6/halves/*.cpp; run.sh there builds and runs them (in WSL, needs GLM)
--take300 tests 300 of them, drawn at random, and as many again of those that jump through a table in their constants.
--spoil0.5 puts one mistake halfway in every rewritten shader: then the test has to fail (unless the spot has two equal halves or a zero).
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import json, random, re, struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools/m6'))
import halves
SHIM = r'''
#define GLM_FORCE_SWIZZLE
#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cstdlib>
#include <set>
using namespace glm;
#define fma z_fma
#define saturate z_saturate
#define fmin z_fmin
#define fmax z_fmax
#define texture z_texture
#define textureLod z_textureLod
static uvec4 cb0[4096], cb1[4096], cb2[4096], cb3[4096], cb4[4096], cb5[4096], cb6[4096], cb7[4096], cb8[4096], cb9[4096], cb10[4096], cb11[4096], cb12[4096];
static vec4 rscale[65]; static uint gm[4096];
#define VARS(X) X(0)X(1)X(2)X(3)X(4)X(5)X(6)X(7)X(8)X(9)X(10)X(11)X(12)X(13)X(14)X(15)X(16)X(17)X(18)X(19)X(20)X(21)X(22)X(23)X(24)X(25)X(26)X(27)X(28)X(29)X(30)X(31)
#define V(n) static vec4 v##n;
VARS(V)
static vec4 c0, c1, c2, c3, gl_FragCoord, gl_Position; static float gl_FragDepth; static bool gl_FrontFacing, DISC; static int gl_InstanceIndex, gl_VertexIndex;
#define GMR(i) gm[(i) & 4095u]
#define cbr(cb, off) cb[((off) >> 4) & 127u][((off) >> 2) & 3u]
static uint as_u(uint x) { return x; } static uint as_u(int x) { return uint(x); }
static uint as_u(float x) { return x != x ? 0x7FC00000u : floatBitsToUint(x); }
static float as_f(uint x) { return uintBitsToFloat(x); }
static float saturate(float x) { return x != x ? 0.0f : clamp(x, 0.0f, 1.0f); } static vec2 saturate(vec2 x) { return vec2(saturate(x.x), saturate(x.y)); }
static float fma(float a, float b, float c) { return __builtin_fmaf(a, b, c); } static vec2 fma(vec2 a, vec2 b, vec2 c) { return vec2(fma(a.x, b.x, c.x), fma(a.y, b.y, c.y)); }
static float fmin(float a, float b) { return a != a ? b : (b != b ? a : min(a, b)); } static float fmax(float a, float b) { return a != a ? b : (b != b ? a : max(a, b)); }
static uint pk(float x) { return x != x ? 0x7E00u : packHalf2x16(vec2(x, 0.0f)) & 0xFFFFu; }
#define packHalf2x16(v) pk((v).x)
static float h2f(uint h) { return unpackHalf2x16(h & 0xFFFFu).x; }
static float hf(float x) { return h2f(pk(x)); }
static vec2 hx(uint v, uint swz) { if (swz == 1u) return vec2(uintBitsToFloat(v)); vec2 h(h2f(v), h2f(v >> 16)); return swz == 2u ? vec2(h.x) : (swz == 3u ? vec2(h.y) : h); }
static uint hpack(vec2 r, uint merge, uint old) { if (merge == 1u) return as_u(r.x); uint lo = pk(r.x), hi = pk(r.y);
    if (merge == 2u) return (old & 0xFFFF0000u) | lo; if (merge == 3u) return (old & 0xFFFFu) | (hi << 16); return lo | (hi << 16); }
static float fswzadd(float a, float b, uint swz, uint lane) { uint m = (swz >> ((lane & 3u) * 2u)) & 3u; float ma = m == 1u ? -1.0f : (m == 3u ? 0.0f : 1.0f), mb = m == 2u ? -1.0f : 1.0f; return a * ma + b * mb; }
static uint subgroupShuffleXor(uint v, uint) { return v ^ 0x00300000u; }
static uint gl_SubgroupInvocationID = 1;
static vec2 uvs(vec2 u, vec4) { return u; } static vec3 nn3(vec3 v) { return v; }
static vec4 look(int unit, std::initializer_list<float> a) { uint64_t h = 1469598103934665603ull + unit; for (float f : a) { h ^= as_u(f); h *= 1099511628211ull; h ^= h >> 29; }
    vec4 r; for (int i = 0; i < 4; i++) { h *= 6364136223846793005ull; h += 1442695040888963407ull; r[i] = float(uint(h >> 40)) / 16777216.0f; } return r; }
struct Tex { int n; };
#define T(n) static Tex t##n = {n};
VARS(T)
static vec4 texture(Tex t, vec2 p) { return look(t.n, {p.x, p.y}); } static vec4 texture(Tex t, vec3 p) { return look(t.n, {p.x, p.y, p.z}); } static vec4 texture(Tex t, vec4 p) { return look(t.n, {p.x, p.y, p.z, p.w}); }
static vec4 textureLod(Tex t, vec2 p, float l) { return look(t.n, {p.x, p.y, l}); } static vec4 textureLod(Tex t, vec3 p, float l) { return look(t.n, {p.x, p.y, p.z, l}); }
static uint64_t seed = 88172645463325252ull; static uint rnd() { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return uint(seed >> 20); }
static float rf() { uint k = rnd() % 12; float x = float(rnd() % 20001) / 10000.0f - 1.0f; return k == 0 ? 0.0f : k == 1 ? 1.0f : k == 2 ? x * 40.0f : k == 3 ? fabsf(x) : x * 2.0f; }
static uint ru() { uint k = rnd() % 8; return k == 0 ? rnd() % 4 : k == 1 ? 0u : floatBitsToUint(rf()); }
static void inputs() {
    uvec4 *B[] = {cb0, cb1, cb2, cb3, cb4, cb5, cb6, cb7, cb8, cb9, cb10, cb11, cb12};
    for (uvec4 *b : B) for (int i = 0; i < 128; i++) b[i] = uvec4(ru(), ru(), ru(), ru());
    for (uint &g : gm) g = ru();
    for (vec4 &r : rscale) r = vec4(rf(), rf(), rf(), rf());
#define R(n) v##n = vec4(rf(), rf(), rf(), rf());
    VARS(R)
    gl_FragCoord = vec4(rf() * 300, rf() * 300, fabsf(rf()), fabsf(rf()) + 0.01f); gl_FrontFacing = rnd() & 1; gl_InstanceIndex = rnd() % 8; gl_VertexIndex = rnd() % 99;
}
static uint64_t way; static void on(uint v) { if ((v & 0x7FFFFFFFu) > 0x7F800000u) v = 0x7FC00000u; way = (way ^ v) * 1099511628211ull; way ^= way >> 31; }
struct Out { uint w[4 * 38 + 3]; };
static Out outputs() { Out o; int n = 0; auto put = [&](vec4 v) { for (int i = 0; i < 4; i++) o.w[n++] = as_u(v[i]); };
#define P(k) put(v##k);
    put(c0); put(c1); put(c2); put(c3); put(gl_Position); put(vec4(gl_FragDepth, 0, 0, 0)); VARS(P) o.w[n++] = DISC; o.w[n++] = uint(way); o.w[n++] = uint(way >> 32); return o; }
static std::set<uint> seen; static uint see(uint pc) { seen.insert(pc); return pc; }
static bool CUT; static bool more(uint k) { if (k < 200u) return true; CUT = true; return false; }     // stopped halfway: the colour says nothing
static void clear() { c0 = c1 = c2 = c3 = gl_Position = vec4(0); gl_FragDepth = 0; DISC = false; way = 1469598103934665603ull; }
'''
def body(t):
    a = t.index('void main() {'); L = t[a:].split('\n')[1:]; L = L[:max(i for i, l in enumerate(L) if l.startswith('}'))]
    cut = [i for i, l in enumerate(L) if 'ltint[' in l]                     # colour changes that come after the game's own work
    if cut: L = L[:cut[0]]
    s = '\n'.join(L).replace('guard < 100000u', 'more(guard)').replace('discard;', '{ DISC = true; return; }').replace('switch (pc)', 'switch (see(pc))')
    s = '\n'.join(l + (f' on({m[1]});' if (m := re.match(r'\s*(r\d+) = ', l)) and l.rstrip().endswith(';') and not re.search(r'hpack\(.*, [023]u, r\d+\);$|(?<!un)packHalf', l) else '') for l in s.split('\n'))
    return re.sub(r'\b(0x[0-9a-fA-F]+|\d+)ul\b', r'\1ull', s)
def main():
    O = Path(sys.argv[1]); D = O / 'halves'; D.mkdir(exist_ok=True); spoil = next((float(a[8:] or .5) for a in sys.argv if a.startswith('--spoil')), None)
    for f in D.glob('*.cpp'): f.unlink()
    done = {}; jobs = []
    files = [(p.name.replace('.', '_'), p) for p in sorted((O / 'glsl').glob('*_*.vert'))]
    for r in json.loads((O / 'latte.json').read_text()):        # which file is whose: latte.json. (The same text is only there once.)
        if r['ok'] and (p := Path(r['gsh_path']).with_suffix('.in.frag')).exists(): files.append((r['pair_id'] + '_frag', p))
    for name, f in files:
        t = f.read_text(encoding='utf-8'); b = t[t.index('void main() {'):]
        if ' = hpack(' not in b or b in done: continue
        done[b] = 1; jobs.append((name, t))
    if take := next((int(a[6:]) for a in sys.argv if a.startswith('--take')), 0):
        random.seed(1); tables = [j for j in jobs if 'pc = t; continue;' in j[1]]; jobs = random.sample(jobs, min(take, len(jobs))); jobs += [j for j in random.sample(tables, min(take, len(tables))) if j not in jobs]
    index = {tuple(l.split()[:2]): [int(x) for x in l.split()[2:4]] for a in (O / 'shaders').iterdir() if (a / 'index.txt').exists() for l in (a / 'index.txt').read_text().splitlines()}
    for name, t in jobs:
        new = halves.rewrite(t)
        if spoil is not None:
            k = [m for m in re.finditer(r'[(,] ?-?(r\d+)([lh])\b(?! =)', new)]
            if not k: print('nothing to spoil in', name); continue
            m = k[int(len(k) * spoil)]; j = m.end(2)
            new = new[:j - 1] + ('h' if new[j - 1] == 'l' else 'l') + new[j:]
            for v in set(re.findall(r'\br\d+[lh]\b', new)):
                if not re.search(rf'\b{v} = 0\.0f', new): new = new.replace('void main() {\n', f'void main() {{\n  float {v} = 0.0f;\n')
        cases = len(set(re.findall(r'case (\d+)u:', t)))
        ins = re.findall(r'in (u?vec4) (a\d+);', t); more = ''.join(f'static {k} {v};\n' for k, v in ins)
        v, p, kind = name.split('_'); s = ('vs', v) if kind == 'vert' else ('fs', p); off, size = index[s]; w = (O / 'blobs' / '_'.join((s[0], s[1] + '.bin'))).read_bytes()[off:off + size]; w += bytes(-len(w) % 4)
        more += f'static const uint own[] = {{ {", ".join(f"{x}u" for x in struct.unpack(f"<{len(w) // 4}I", w)) or "0"} }};\n'     # its own constants, as they are in the game
        more += 'static void inputs2() { memcpy(cb1, own, sizeof own);' + ''.join(f' {v} = {k}(' + ', '.join(['rnd() % 6' if k[0] == 'u' else 'rf()'] * 4) + ');' for k, v in ins) + ' }\n'
        (D / f'{name}.cpp').write_text(SHIM + more + 'static void before() {\n' + body(t) + '\n}\nstatic void after() {\n' + body(new) + '\n}\n' + '''int main() {
    int n = 4000, bad = 0, cut = 0; std::set<uint64_t> kinds;
    for (int i = 0; i < n; i++) { uint64_t s = seed; inputs(); inputs2(); clear(); before(); Out a = outputs(); seed = s; inputs(); inputs2(); clear(); after(); Out b = outputs(); if (CUT) { CUT = false; cut++; a.w[0] = a.w[1] = a.w[2] = a.w[3] = b.w[0] = b.w[1] = b.w[2] = b.w[3] = 0; }     // only the way there counts
        if (memcmp(&a, &b, sizeof a) && ++bad == 1) for (int k = 0; k < 155; k++) if (a.w[k] != b.w[k]) fprintf(stderr, "%d: %08x %08x (%g %g)\\n", k, a.w[k], b.w[k], as_f(a.w[k]), as_f(b.w[k])); uint64_t h = 5381; for (uint w : a.w) h = h * 33 + w; kinds.insert(h); }
    printf("%s ''' + name + ''': %d different of %d; %zu kinds of result; %zu of ''' + str(cases) + ''' parts of the shader reached; %d stopped halfway and compared up to there\\n", bad ? "FAIL" : "ok", bad, n, kinds.size(), seen.size(), cut); }
''', encoding='utf-8', newline='\n')
    (D / 'run.sh').write_text('cd "$(dirname "$0")"\nls *.cpp | sed s/.cpp// | xargs -P 12 -I{} sh -c \'g++ -std=gnu++17 -O1 -w -ffp-contract=off -I../glm/usr/include {}.cpp -o /tmp/zlau_{} 2> {}.err && /tmp/zlau_{} || { echo "FAIL {}: does not build"; grep -m2 error {}.err; }; rm -f /tmp/zlau_{}\'\n', newline='\n')
    print(len(jobs), 'different shaders to test')
if __name__ == '__main__': main()
