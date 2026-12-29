"""Does tools/m6/lean.py leave what the shaders calculate alone? The texts that go to the compiler, made with and without it (latte.py with and without
--plain), are run as C++ with the same random inputs, and compared bit by bit: every register on the way and what comes out.
    test_lean.py <build/m6> <folder with the plain texts> <folder with the lean ones> <folder for the test> [--take300] [--spoil] [--ends] [--sun] [--finite]
writes *.cpp and run.sh there (run.sh <GLM>, in WSL). Files are named after their pair: <vertex shader>_<pixel shader>.vert and .frag.
The w of a pixel is a power of two here: then "times w, divided by w" is exact, and leaving it out must give the same bits.
min, max and clamp follow the chip's rules for values that aren't a number. With --ends --sun the "lean" texts are the ones of tools/m6/sun.py, and in every run
only the sun shines: every list holds one lamp, number 0, of kind 0. --finite puts aside the runs in which "infinite" or "not a number" comes up before the change (0 times that isn't 0, so
leaving out what is multiplied by 0, as tools/m6/dark.py does, may differ then). --spoil puts one mistake in every lean text: then the test has to fail.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import random, re, struct, sys
from pathlib import Path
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
static float z_min(float a, float b) { return a != a ? b : b != b ? a : a < b ? a : b; } static float z_max(float a, float b) { return a != a ? b : b != b ? a : a > b ? a : b; }
static uint z_min(uint a, uint b) { return a < b ? a : b; } static uint z_max(uint a, uint b) { return a > b ? a : b; } static int z_min(int a, int b) { return a < b ? a : b; } static int z_max(int a, int b) { return a > b ? a : b; }
static vec2 z_min(vec2 a, vec2 b) { return vec2(z_min(a.x, b.x), z_min(a.y, b.y)); } static vec2 z_min(vec2 a, float b) { return vec2(z_min(a.x, b), z_min(a.y, b)); }
static float z_clamp(float x, float a, float b) { return z_min(z_max(x, a), b); } static float z_clamp(float x, double a, double b) { return z_clamp(x, float(a), float(b)); }
static int z_clamp(int x, int a, int b) { return z_min(z_max(x, a), b); } static uint z_clamp(uint x, uint a, uint b) { return z_min(z_max(x, a), b); }
static float z_max(float a, double b) { return z_max(a, float(b)); } static float z_min(float a, double b) { return z_min(a, float(b)); }
static float z_fma(float a, float b, float c) { return __builtin_fmaf(a, b, c); } static vec2 z_fma(vec2 a, vec2 b, vec2 c) { return vec2(z_fma(a.x, b.x, c.x), z_fma(a.y, b.y, c.y)); }
static float z_d(float x) { return x * 0.5f; }
#define min z_min
#define max z_max
#define clamp z_clamp
#define fma z_fma
#define texture z_texture
#define textureLod z_textureLod
#define textureGrad z_textureGrad
#define textureGather z_textureGather
#define dFdx z_d
#define dFdy z_d
#define CBS(X) X(0)X(1)X(2)X(3)X(4)X(5)X(6)X(7)X(8)X(9)X(10)X(11)X(12)X(13)X(14)X(15)X(16)X(17)
#define C(n) static uvec4 cb##n[4096];
CBS(C)
static uvec4 gm[4096]; static vec4 rscale[65];
static const bool SUN = false;      // --sun: how many lamps there are is asked in the lower half of the game's memory (always 1), which ones in the upper half (always number 0)
struct Table { const uvec4 *p; };
static uvec4 texelFetch(Table t, ivec2 p, int) { if (SUN && t.p == gm) return uvec4(p.y * 256 + p.x < 32768 ? 1u : 0u); return t.p[(p.y * 256 + p.x) & 4095]; }
#define cbr(cb, off) cb[z_min((off) >> 4, 4095u)][((off) >> 2) & 3u]
#define VARS(X) X(0)X(1)X(2)X(3)X(4)X(5)X(6)X(7)X(8)X(9)X(10)X(11)X(12)X(13)X(14)X(15)X(16)X(17)X(18)X(19)X(20)X(21)X(22)X(23)X(24)X(25)X(26)X(27)X(28)X(29)X(30)X(31)
#define V(n) static vec4 v##n;
VARS(V)
static vec4 c0, c1, c2, c3, c4, c5, c6, c7, gl_FragCoord, gl_Position; static float gl_FragDepth; static bool gl_FrontFacing, DISC; static int gl_InstanceID, gl_VertexID, gl_InstanceIndex, gl_VertexIndex;
static uint bitsof(float x) { return x != x ? 0x7FC00000u : floatBitsToUint(x); }
static vec4 look(int unit, std::initializer_list<float> a) { uint64_t h = 1469598103934665603ull + unit; for (float f : a) { h ^= bitsof(f); h *= 1099511628211ull; h ^= h >> 29; }
    vec4 r; for (int i = 0; i < 4; i++) { h *= 6364136223846793005ull; h += 1442695040888963407ull; r[i] = float(uint(h >> 40)) / 16777216.0f; } return r; }
template<int KIND> struct Tex { int n; };      // 2: size of two numbers, 3: of three
static ivec2 textureSize(Tex<2> t, int l) { return ivec2(256 >> (l & 7), 128 >> (l & 7)); } static ivec3 textureSize(Tex<3> t, int l) { return ivec3(256 >> (l & 7), 128 >> (l & 7), 4); }
template<int K> static vec4 texture(Tex<K> t, vec2 p) { return look(t.n, {p.x, p.y}); } template<int K> static vec4 texture(Tex<K> t, vec3 p) { return look(t.n, {p.x, p.y, p.z}); } template<int K> static vec4 texture(Tex<K> t, vec4 p) { return look(t.n, {p.x, p.y, p.z, p.w}); }
template<int K> static vec4 texture(Tex<K> t, vec2 p, float l) { return look(t.n, {p.x, p.y, l, 1}); } template<int K> static vec4 texture(Tex<K> t, vec3 p, float l) { return look(t.n, {p.x, p.y, p.z, l, 1}); }
template<int K> static vec4 textureLod(Tex<K> t, vec2 p, float l) { return look(t.n, {p.x, p.y, l}); } template<int K> static vec4 textureLod(Tex<K> t, vec3 p, float l) { return look(t.n, {p.x, p.y, p.z, l}); } template<int K> static vec4 textureLod(Tex<K> t, vec4 p, float l) { return look(t.n, {p.x, p.y, p.z, p.w, l}); }
template<int K, class P, class D> static vec4 textureGrad(Tex<K> t, P p, D, D) { return texture(t, p); }
template<int K> static vec4 texelFetch(Tex<K> t, ivec2 p, int l) { return look(t.n, {float(p.x), float(p.y), float(l)}); } template<int K> static vec4 texelFetch(Tex<K> t, ivec3 p, int l) { return look(t.n, {float(p.x), float(p.y), float(p.z), float(l)}); }
static uint64_t seed = 88172645463325252ull; static uint rnd() { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return uint(seed >> 20); }
static float rf() { uint k = rnd() % 12; float x = float(rnd() % 20001) / 10000.0f - 1.0f; return k == 0 ? 0.0f : k == 1 ? 1.0f : k == 2 ? x * 40.0f : k == 3 ? fabsf(x) : x * 2.0f; }
static uint ru() { uint k = rnd() % 32; return k < 4 ? rnd() % 4 : k < 6 ? 0u : k == 6 ? 0x7FC00000u : k == 7 ? 0x7F800000u : floatBitsToUint(rf()); }
static void inputs() {
#define F(n) for (int i = 0; i < 256; i++) cb##n[i] = uvec4(ru(), ru(), ru(), ru());
    CBS(F)
    for (uvec4 &g : gm) g = uvec4(ru(), ru(), ru(), ru());
    for (int i = 0; i < 65; i++) rscale[i] = i < 32 ? vec4(1, 1, 0, 0) : vec4(1 + rnd() % 8, 0, 0, 0);
#define R(n) v##n = vec4(rf(), rf(), rf(), rf());
    VARS(R)
    gl_FragCoord = vec4(rf() * 300, rf() * 300, fabsf(rf()), ldexpf(1.0f, int(rnd() % 12) - 8)); gl_FrontFacing = rnd() & 1; gl_InstanceID = gl_InstanceIndex = rnd() % 8; gl_VertexID = gl_VertexIndex = rnd() % 99;
}
// By chance alone hardly any run gets into the loop over the lamps. So every other run has lamps: the places of the two lists (how many reach this square of the
// screen, and which) are possible ones, the lists hold small numbers, and every lamp in the table (cb10, 9 rows each) is of one of the kinds there are.
static void lamps() {
    for (int i = 64; i < 128; i++) { cb0[i].x = 4 * (rnd() % 64); cb0[i].y = 1; }      // (the game's memory starts at 1 0000 0000)
    for (uvec4 &g : gm) for (int k = 0; k < 4; k++) { uint r = rnd() % 16; g[k] = r == 0 ? 0xFFFFFFFFu : r == 1 ? 0u : 1 + rnd() % 5; }
    for (int i = 0; i < 4096; i++) cb10[i] = uvec4(floatBitsToUint(rf()), floatBitsToUint(rf()), floatBitsToUint(rf()), floatBitsToUint(rf()));
    for (int i = 0; i < 4096; i += 9) cb10[i].x = rnd() % 4;
    for (int i = 0; i < 256; i++) for (int k = 0; k < 4; k++) if (cb4[i][k] == 0x7FC00000u || cb4[i][k] == 0x7F800000u) cb4[i][k] = 0x3F800000u;
    if (SUN) { for (int i = 64; i < 128; i++) cb0[i].x = i == 81 ? 32768 * 16 : 0; cb10[0].x = cb15[0].x = 0; }
    if ((rnd() & 1) || SUN) cb4[28] = uvec4(floatBitsToUint(1280.0f), floatBitsToUint(720.0f), floatBitsToUint(1.0f), floatBitsToUint(1.0f)), gl_FragCoord.x = float(rnd() % 1280) + 0.5f, gl_FragCoord.y = float(rnd() % 720) + 0.5f;
}
static bool been[2][60000]; static int side;
// 16-bit numbers: the chip has none, so the converter works them out in 32 bits. Where one goes through a register it is rounded, and a lean text may skip that:
// a last bit more exact. Here both round every time, as the Switch does, so anything else that differs shows. (And the sign of "not a number" says nothing.)
static uint half2(vec2 v) { uint k = packHalf2x16(v); if ((k & 0x7FFFu) > 0x7C00u) k = (k & 0xFFFF0000u) | 0x7E00u; if ((k & 0x7FFF0000u) > 0x7C000000u) k = (k & 0xFFFFu) | 0x7E000000u; return k; }
static float to_half(float x) { return unpackHalf2x16(half2(vec2(x, 0.0f))).x; }
static const bool ENDS = false;      // --ends: only what comes out counts, not the way there (tools/m6/join.py puts things in another order)
static const bool FINITE = false; static bool ODD;
static uint64_t way; static uint trail[20000], where[20000], length_;
#define on(v) on_(v, __LINE__)
static void on_(uint v, uint line) { if (side == 0 && (v & 0x7F800000u) == 0x7F800000u) ODD = true; if ((v & 0x7FFFFFFFu) > 0x7F800000u) v = 0x7FC00000u; way = (way ^ v) * 1099511628211ull; way ^= way >> 31; been[side][line % 60000] = true; if (length_ < 20000) { where[length_] = line; trail[length_++] = v; } }
struct Out { uint w[4 * 41 + 3]; };
static Out outputs() { Out o; memset(&o, 0, sizeof o); int n = 0; auto put = [&](vec4 v) { for (int i = 0; i < 4; i++) o.w[n++] = bitsof(v[i]); };
#define P(k) put(v##k);
    put(c0); put(c1); put(c2); put(c3); put(c4); put(c5); put(c6); put(c7); put(gl_Position); VARS(P) o.w[n++] = bitsof(gl_FragDepth); o.w[n++] = DISC; if (!ENDS) { o.w[n++] = uint(way); o.w[n++] = uint(way >> 32); } return o; }
static bool CUT; static bool more(uint k) { if (k < 200u) return true; CUT = true; return false; }     // stopped halfway: the colour says nothing
static void clear() { c0 = c1 = c2 = c3 = c4 = c5 = c6 = c7 = gl_Position = vec4(0); gl_FragDepth = 0; DISC = false; way = 1469598103934665603ull; length_ = 0; }
'''
def cpp(t, first):
    """One shader's text as C++: what comes from outside is shared (SHIM), the rest stays as it is. Also gives the inputs that are declared for this shader only."""
    own = []
    def line(l):
        if l.startswith(('#version', '#extension', '#define cbr', 'invariant ', 'precise ', 'precision ')): return ''
        if not l.startswith(('layout(', 'uniform ')): return l
        if m := re.search(r'uniform usampler2D (cb\d+)_tex;', l): return f'static const Table {m[1]}_tex = {{{m[1]}}};'
        if m := re.search(r'uniform usampler2D (fsgmem_tex|gmem_tex);', l): return f'static const Table {m[1]} = {{gm}};'
        if m := re.search(r'uniform (i|u)?sampler(\w+) t(\d+);', l): own.append(f'static const Tex<{3 if "Array" in m[2] or "3D" in m[2] else 2}> t{m[3]} = {{{m[3]}}};'); return ''
        if m := re.search(r'\bin (\w+) (a\d+);', l): own.append(f'static {m[1]} {m[2]};'); return ''
        if re.search(r'\b(in|out) vec4 [vc]\d+;', l) or re.search(r'uniform (CB\d+|RScale) \{', l): return ''
        if m := re.search(r'uniform (_\w+) \{ (\w+) (\w+)(\[\d+\])?; \};', l): return f'static {m[2]} {m[3]}{m[4] or ""};'
        if m := re.search(r'uniform FsGMem \{ uvec4 fsgmem\[(\d+)\]; \};', l): return 'static uvec4 *const fsgmem = gm;'
        raise ValueError('a declaration this test does not know: ' + l)
    s = '\n'.join(map(line, t.split('\n')))
    # Reads of 16 or 8 bytes from the game's memory: the Switch only allows them at a multiple of that. (The converter counts on it; random addresses don't do it.)
    run = re.compile(r'((?:^\s*if \(ok\) r\d+ = GMR\(\(ga\.x >> 2u\) \+ [0-3]u\); else r\d+ = 0u;\n)+)', re.M)
    s = run.sub(lambda m: m[1].replace('(ga.x >> 2u)', {4: '((ga.x >> 4u) << 2u)', 2: '((ga.x >> 3u) << 1u)'}.get(m[1].count('\n'), '(ga.x >> 2u)')), s)
    # An array of the shader's own is made smaller if it doesn't fit in the registers; lean ones need that less. Random places in it only agree if both are as small.
    s = re.sub(r'(lmem\[\(+.*?) & \d+u\) >> 2u\]', r'\1 & 31u) >> 2u]', s); s = re.sub(r'(lmem\[(?!.*>> 2u\]).*?) & \d+u\]', r'\1 & 31u]', s)
    s = re.sub(r'\b(guard\d*) < (?:100000|128)u?\b', r'more(\1)', s).replace('discard;', '{ DISC = true; return; }')
    a = s.index('void main() {')
    s = s[:a] + '\n'.join(l + (f' on({m[1]});' if (m := re.match(r'\s*(r\d+) = ', l)) and l.rstrip().endswith(';') else '') for l in s[a:].split('\n'))
    s = re.sub(r'\.([xyzw]{2,4})\b(?!\()', r'.\1()', s)          # several numbers of a vector: a function in GLM
    s, n = re.subn(r'^float hf\(float x\) \{ return x; \}$', 'static float hf(float x) { return to_half(x); }', s, flags=re.M)
    if ' hf(' in s and not n: raise ValueError('hf() is not what this test knows')
    s = re.sub(r'\bpackHalf2x16\(', 'half2(', s)
    return re.sub(r'\bprecise\b', '', s), own
def main():
    O, A, B, D = (Path(a).resolve() for a in sys.argv[1:5]); D.mkdir(exist_ok=True); spoil = '--spoil' in sys.argv
    for f in D.glob('*.cpp'): f.unlink()
    files = [f for f in sorted(B.iterdir()) if f.suffix in ('.vert', '.frag') and '.in.' not in f.name and (A / f.name).exists()]
    index = {tuple(l.split()[:2]): [int(x) for x in l.split()[2:4]] for a in (O / 'shaders').iterdir() if (a / 'index.txt').exists() for l in (a / 'index.txt').read_text().splitlines()}
    done = set(); jobs = []; random.seed(2); random.shuffle(files); take = next((int(a[6:]) for a in sys.argv if a.startswith('--take')), len(files)); same = 0
    for f in files:
        if len(jobs) >= take: break
        a, b = (A / f.name).read_text(encoding='utf-8'), f.read_text(encoding='utf-8')
        if b in done: continue
        done.add(b)
        if a == b: same += 1; continue
        jobs.append((f.name.replace('.', '_'), a, b))
    for name, a, b in jobs:
        if spoil:
            i = b.index('void main() {'); k = list(re.finditer(r'(?<=\)\[|\w\[)([0-3])(?=\]\)*;|\]\)* [-+*])', b[i:]))
            if not k: print('nothing to spoil in', name); continue
            m = random.choice(k); j = i + m.start(); b = b[:j] + str(int(m[1]) ^ 1) + b[j + 1:]
        try: (x, own), (y, _) = cpp(a, 1), cpp(b, 0)
        except ValueError as e: print(name, e); continue
        ins = [d.split()[1:] for d in own if re.search(r' a\d+;', d)]
        v, p, kind = name.split('_'); s = ('vs', v) if kind == 'vert' else ('fs', p); off, size = index[s]; w = (O / 'blobs' / f'{s[0]}_{s[1]}.bin').read_bytes()[off:off + size]; w += bytes(-len(w) % 4)
        own.append(f'static const uint mine[] = {{ {", ".join(f"{q}u" for q in struct.unpack(f"<{len(w) // 4}I", w)) or "0"} }};')        # its own constants, as they are in the game
        text = (SHIM.replace('ENDS = false', 'ENDS = true') if '--ends' in sys.argv else SHIM).replace('FINITE = false', f'FINITE = {str("--finite" in sys.argv).lower()}').replace('SUN = false', f'SUN = {str("--sun" in sys.argv).lower()}') + '\n'.join(dict.fromkeys(own)) + '\nnamespace before {\n' + x.replace('void main()', 'static void run()') + '\n}\nnamespace after {\n' + y.replace('void main()', 'static void run()') + '\n}\n'
        text += 'static void own_inputs() {' + ''.join(f' {n[:-1]} = {k}(' + ', '.join(['rnd() % 6' if k[0] in 'ui' else 'rf()'] * 4) + ');' for k, n in ins) + ' memset(cb1, 0, sizeof cb1); memcpy(cb1, mine, sizeof mine); }\n'
        text += '''static uint first[20000], first_at[20000];
static int reached(int s) { int n = 0; for (bool b : been[s]) n += b; return n; }
int main() {
    int n = 3000, bad = 0, cut = 0, odd = 0; std::set<uint64_t> kinds;
    for (int i = 0; i < n; i++) {
        uint64_t s = seed; side = 0; ODD = false; inputs(); if (i & 1 || SUN) lamps(); own_inputs(); clear(); before::run(); Out a = outputs(); uint la = length_; memcpy(first, trail, sizeof first); memcpy(first_at, where, sizeof first);
        seed = s; side = 1; inputs(); if (i & 1 || SUN) lamps(); own_inputs(); clear(); after::run(); Out b = outputs();
        if (CUT) { CUT = false; cut++; continue; }
        if (FINITE && ODD) { odd++; continue; }
        uint64_t h = 5381; for (uint w : a.w) h = h * 1099511628211ull ^ w; kinds.insert(h);
        if (memcmp(&a, &b, sizeof a) && ++bad == 1) {
            for (int k = 0; k < 167; k++) if (a.w[k] != b.w[k]) fprintf(stderr, "%d: %08x %08x\\n", k, a.w[k], b.w[k]);
            for (uint k = 0; k < 20000; k++) if (first[k] != trail[k]) { fprintf(stderr, "step %u of %u/%u: %08x %08x, lines %u and %u\\n", k, la, length_, first[k], trail[k], first_at[k], where[k]); break; }
        }
    }
    printf("%s ''' + name + ''': %d different of %d; %zu kinds of result; %d stopped halfway, %d put aside; ran %d of %d lines before, %d of %d after\\n", bad ? "FAIL" : "ok", bad, n, kinds.size(), cut, odd, reached(0), ''' + str(x.count(' on(')) + ''', reached(1), ''' + str(y.count(' on(')) + '''); return 0; }
'''
        (D / f'{name}.cpp').write_text(text, encoding='utf-8', newline='\n')
    (D / 'run.sh').write_text('cd "$(dirname "$0")"\nls *.cpp | sed s/.cpp// | xargs -P 12 -I{} sh -c \'g++ -std=gnu++17 -O1 -w -ffp-contract=off -I$1/usr/include {}.cpp -o {}.run 2> {}.err && ./{}.run 2>> {}.err || echo "FAIL {}: did not build or run"; rm -f {}.run\' > out.txt\n'.replace('$1', "'\"$1\"'") + 'grep -v ^ok out.txt | head -20; echo "$(grep -c ^ok out.txt) ok, $(grep -vc ^ok out.txt) not"\n')
    print(len(jobs), 'different texts to test;', same, 'that lean.py leaves alone'); assert jobs, 'nothing to test'
if __name__ == '__main__': main()
