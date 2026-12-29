"""Does runtime/la/nvn/lamps.h put the same lamps on the same tiles as the game's own compute shader? The shader is run as C++ next to it, with
random cameras and lamps. Then the same with mistakes put into lamps.h, one at a time: each of those has to be noticed.
    test_lamps.py <build/m6>       makes build/m6/lamps/; run.sh there builds and runs it (in WSL, needs GLM)
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import re, sys
from pathlib import Path
R = Path(__file__).resolve().parents[1]
O = Path(sys.argv[1]); D = O / 'lamps'; D.mkdir(exist_ok=True)
t = (O / 'glsl/cb16e97427f226219.comp').read_text(encoding='utf-8')
b = t[t.index('void main() {'):].replace('void main() {', 'static void game() {')
b = re.sub(r'\b(0x[0-9a-fA-F]+|\d+)ul\b', r'\1ull', b)
SHIM = r'''
#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
using namespace glm;
#include LAMPS_H
#define fma __builtin_fmaf
#define fmin z_fmin
#define fmax z_fmax
#define cos cosf
#define sin sinf
#define sqrt sqrtf
#define abs fabsf
static uint as_u(uint x) { return x; } static uint as_u(float x) { return floatBitsToUint(x); } static float as_f(uint x) { return uintBitsToFloat(x); }
static float inversesqrt(float x) { return 1.0f / sqrtf(x); }
static float fmin(float a, float b) { return a != a ? b : (b != b ? a : a < b ? a : b); } static float fmax(float a, float b) { return a != a ? b : (b != b ? a : a > b ? a : b); }
static vec2 hx(uint v, uint swz) { vec2 h = unpackHalf2x16(v); return swz == 2u ? vec2(h.x) : swz == 3u ? vec2(h.y) : h; }
static uint hpack(vec2 r, uint, uint old) { return (old & 0xFFFF0000u) | (packHalf2x16(vec2(r.x, 0)) & 0xFFFFu); }
static uvec4 cb0[64], cb1[16], cb4[32]; static uvec3 gl_WorkGroupID, gl_LocalInvocationID;
static uint gm[0x10000]; struct { uint w[4]; } gfast_;
#define GMR(i) gm[i]
#define GMW(i, v) gm[i] = (v)
static uint gfind(uint) { return 0xFFFFFFFFu; }
'''
MAIN = r'''
static float U(float a, float b) { return a + (b - a) * (float)(rand() / (RAND_MAX + 1.0)); }
int main() {
    enum { LAMP = 0x1000, SIZE = 0x3000, LISTS = 0x4000, COUNTS = 0x30000 };
    const float K[4] = { -0.018729299306869507f, -0.2121143937110901f, 1.5707287788391113f, 3.1415927410125732f };
    for (int i = 0; i < 4; i++) cb1[0][i] = as_u(K[i]);
    long tiles = 0, on = 0, bad = 0, full = 0, kinds[3] = {0};
    for (int scene = 0; scene < 1500; scene++) {
        memset(gm, 0, sizeof gm); memset(cb4, 0, sizeof cb4);
        int size = scene % 5 == 4 ? 4 : scene % 5 == 3 ? 2 : 3; float W = scene & 1 ? 1920 : 1280, H = W * 9 / 16, T = size == 2 ? 32 : size == 3 ? 64 : 80;
        uint across = (uint)ceilf(W / T), down = (uint)ceilf(H / T);
        float yaw = U(0, 6.3f), tip = U(-1.2f, 0.3f), at[3] = { U(-50, 50), U(0, 20), U(-50, 50) }, Y = cosf(yaw), S = sinf(yaw), P = cosf(tip), Q = sinf(tip);
        float M[3][4] = { { Y, 0, -S, 0 }, { S * Q, P, Y * Q, 0 }, { S * P, -Q, Y * P, 0 } };
        for (int r = 0; r < 3; r++) { for (int c = 0; c < 3; c++) M[r][3] -= M[r][c] * at[c]; for (int c = 0; c < 4; c++) cb4[9 + r][c] = as_u(M[r][c]); }
        float nearest = U(0.1f, 5), furthest = U(20, 200);
        cb4[27] = uvec4(as_u(nearest), as_u(furthest), as_u(U(0.2f, 1.4f)), as_u(W / H)); cb4[28] = uvec4(as_u(W), as_u(H), 0, 0);
        for (int i = 0; i < 32; i++) {
            uint *L = gm + LAMP / 4 + i * 36; int kind = rand() % 8; kind = kind == 0 ? 0 : kind < 5 ? 1 : 2;
            L[0] = kind; L[1] = rand() % 4 ? 1 : 0; if (kind == 0 && rand() % 2) L[1] = 0;
            float z = -U(-5, furthest * 1.1f), v[3] = { U(-.8f, .8f) * z, U(-.5f, .5f) * z, z }, d[3] = { U(-1, 1), U(-1, 1), U(-1, 1) }, n = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + 1e-6f;
            for (int c = 0; c < 3; c++) { L[12 + c] = as_u(at[c] + M[0][c] * v[0] + M[1][c] * v[1] + M[2][c] * v[2]); L[16 + c] = as_u(d[c] / n); }
            L[15] = as_u(1.0f); float a = U(-.3f, 1), b = U(-.3f, 1);
            L[32] = as_u(U(0.5f, 25)); L[33] = as_u(a); L[34] = as_u(b); L[35] = 0; kinds[kind] += L[1];
        }
        gm[SIZE / 4] = size;
        cb0[32] = uvec4(across, down, 1, 0); cb0[40] = uvec4(LAMP, 1, 0, 0); cb0[42] = uvec4(SIZE, 1, 0, 0); cb0[49] = uvec4(LISTS, 1, 0, 0); cb0[50] = uvec4(COUNTS, 1, 0, 0);
        static uint8_t lists[1 << 20], counts[1 << 14]; memset(lists, 0, sizeof lists);
        for (uint y = 0; y < down; y++) for (uint x = 0; x < across; x++) { gl_WorkGroupID = uvec3(x, y, 0); game(); }
        lamps_sort((uint8_t *)cb4, (uint8_t *)gm + LAMP, gm[SIZE / 4], across, down, lists, counts);
        for (uint i = 0; i < across * down; i++) {
            uint n = gm[COUNTS / 4 + i]; tiles++; on += n; full += n == 16;
            if (n != ((uint *)counts)[i] || memcmp(gm + LISTS / 4 + i * 16, lists + i * 64, n * 4)) bad++;
        }
    }
    printf("%s: %ld of %ld tiles different (%ld lamps on tiles, %ld full tiles; lamps on: %ld everywhere, %ld bulbs, %ld cones)\n", NAME, bad, tiles, on, full, kinds[0], kinds[1], kinds[2]);
    return bad * 100000 > tiles;            /* (one in 100,000 may differ: a lamp that ends exactly on a tile's edge, rounded another way) */
}
'''
(D / 'test.cpp').write_text(SHIM + b + MAIN, encoding='utf-8', newline='\n')
real = (R / 'runtime/la/nvn/lamps.h').read_text(encoding='utf-8')
spoils = [('at < -L[i].reach', 'at < -L[i].reach * 0.98f'), ('L[i].dd - dn * dn', 'L[i].dd - dn'), ('x = a < b ? a : b', 'x = a < b ? b : a'), ('if (x < 0) angle', 'if (x > 9) angle'),
          ('{ 0, 0, -1, -nearest }', '{ 0, 0, -1, 0 }'), ('{ 0, 0, 1, furthest }', '{ 0, 0, 1, 9999 }'), ('size == 4 ? 80.0f', 'size == 4 ? 64.0f'), ('!lamps_u32(p + 4) ||', ''),
          ('&& L[i].kind; s++', '; s++'), ('if (!(end < 0)) continue;', ''), ('if (!(at < 0)) continue;', ''), ('x0 * a, 0 }', 'x1 * a, 0 }'), ('-y1 * e, 0 }', '-y0 * e, 0 }'), ('0.07426100224256516f', '0.0f'), ('count < LAMPS_PER_TILE', 'count < 15')]
for f in D.glob('lamps*.h'): f.unlink()
(D / 'lamps.h').write_text(real, encoding='utf-8', newline='\n')
at = re.search(r'\n\w[\w ]* lamps_trim\(', real).start()      # (only lamps_sort is tested here, which comes before lamps_trim)
for i, (a, c) in enumerate(spoils):
    assert real[:at].count(a) == 1, a
    (D / f'lamps_spoiled{i:02}.h').write_text(real[:at].replace(a, c) + real[at:], encoding='utf-8', newline='\n')
(D / 'run.sh').write_text('''cd "$(dirname "$0")"
one() { n=$(basename $1 .h); g++ -std=gnu++17 -O2 -w -ffp-contract=off -I../glm/usr/include -I. -DLAMPS_H="\\"$1\\"" -DNAME="\\"$n\\"" test.cpp -o /tmp/zlau_$n || { echo "$n: does not build"; return; }
  if /tmp/zlau_$n; then [ $n = lamps ] && echo "ok" || echo "  ^ this mistake was NOT noticed"; else [ $n = lamps ] && echo "FAIL"; fi; rm -f /tmp/zlau_$n; }
for f in lamps.h lamps_spoiled*.h; do one $f 2>&1; done
''', encoding='utf-8', newline='\n')
