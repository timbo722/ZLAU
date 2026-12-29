// For code made by recompiler/lanes.py: the lanes of vector registers as local variables.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
#include "cpu.h"

#define LN_V(r, l) (((zlau_u32u *)c->v[r].b)[l])        // as in the game's memory: the lowest byte first
#define LN_M(ea, o) (*(zlau_u32u *)(mem + (uint32_t)(ea) + (o)))
#if ZLAU_HOST_BE
#define LN_TURN(x) __builtin_bswap32(x)
#else
#define LN_TURN(x) (x)
#endif
ZLAU_ALWAYS_INLINE float ln_f(uint32_t u) { union { uint32_t u; float f; } x; x.u = u; return x.f; }
ZLAU_ALWAYS_INLINE uint32_t ln_u(float f) { union { uint32_t u; float f; } x; x.f = f; return x.u; }
ZLAU_ALWAYS_INLINE float ln_neg(float a) {              // (not left to the compiler: it turns -(a / b) into -a / b, another sign if that isn't a number)
#if defined(__PPC__)
    __asm__("fneg %0, %1" : "=f"(a) : "f"(a));
    return a;
#else
    return -a;
#endif
}
// as the ARM does them: +0 is more than -0, and what isn't a number stays so
ZLAU_ALWAYS_INLINE float ln_max(float a, float b) { return a > b ? a : a < b ? b : a == b ? (a == 0.0f ? ln_f(ln_u(a) & ln_u(b)) : a) : a + b; }
ZLAU_ALWAYS_INLINE float ln_min(float a, float b) { return a < b ? a : a > b ? b : a == b ? (a == 0.0f ? ln_f(ln_u(a) | ln_u(b)) : a) : a + b; }
ZLAU_ALWAYS_INLINE float ln_maxnm(float a, float b) { return a != a && b == b ? b : b != b && a == a ? a : ln_max(a, b); }
ZLAU_ALWAYS_INLINE float ln_minnm(float a, float b) { return a != a && b == b ? b : b != b && a == a ? a : ln_min(a, b); }
// one step of Newton's for 1/x and 1/sqrt(x); infinity times 0 counts as 0
ZLAU_ALWAYS_INLINE float ln_recps(float a, float b) { float r = __builtin_fmaf(ln_neg(a), b, 2.0f); return __builtin_expect(r != r, 0) && a == a && b == b ? 2.0f : r; }
ZLAU_ALWAYS_INLINE float ln_rsqrts(float a, float b) { float r = __builtin_fmaf(ln_neg(a), b, 3.0f); return __builtin_expect(r != r, 0) && a == a && b == b ? 1.5f : r * 0.5f; }
float ln_rsqrte(Cpu *c, float a);                       // simd_ops.c, both
float ln_recpe(Cpu *c, float a);
// to whole numbers, towards 0; too big: the biggest; not a number: 0
ZLAU_ALWAYS_INLINE uint32_t ln_tos(float a) {
#if defined(__WIIU__)
    union { double d; uint32_t u[2]; } x;
    __asm__("fctiwz %0, %1" : "=d"(x.d) : "f"(a));
    return a != a ? 0u : x.u[1];
#else
    return a != a ? 0u : a >= 2147483648.0f ? 0x7FFFFFFFu : a <= -2147483648.0f ? 0x80000000u : (uint32_t)(int32_t)a;
#endif
}
ZLAU_ALWAYS_INLINE uint32_t ln_tou(float a) { return !(a > 0.0f) ? 0u : a >= 4294967296.0f ? ~0u : a >= 2147483648.0f ? ln_tos(a - 2147483648.0f) ^ 0x80000000u : ln_tos(a); }
