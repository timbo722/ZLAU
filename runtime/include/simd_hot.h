// For the busiest functions only (`*_hot_*.c`):
//   - loads and stores with the address of the game's memory in a local (HLD*, HST*, HLDF32, HSTF32)
//   - sums with floats as floats of C (as long as the game hasn't changed how the processor rounds)
//   - a square root without the C library's error handling, and turbo_isync() for "is this already set up?"
//   - the most used vector instructions, written out in place
//   - library functions, called directly
// GPL-3.0: see LICENSE. Not written for ZLAU first: CREDITS.md says where it is from. Changed for ZLAU in December 2026: names and comments.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "simd.h"
#include "rpl_shared.h"

#ifdef __WIIU__
// the C library's functions without their error handling
extern float __ieee754_sqrtf(float);
extern float __ieee754_acosf(float);
extern float __ieee754_expf(float);
#define turbo_sqrtf(x) __ieee754_sqrtf(x)
#define turbo_acosf(x) __ieee754_acosf(x)
#define turbo_expf(x)  __ieee754_expf(x)
#else
#define turbo_sqrtf(x) sqrtf(x)
#define turbo_acosf(x) acosf(x)
#define turbo_expf(x)  expf(x)
#endif

ZLAU_ALWAYS_INLINE void turbo_isync(void) {
#ifdef __WIIU__
    __asm__ volatile("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
}

// library functions of our own, without a search in the table of functions
void hle_memcpy(Cpu *c);
void hle_memmove(Cpu *c);
void hle_memset(Cpu *c);
void hle_memcmp(Cpu *c);
void hle_bcmp(Cpu *c);
void hle_strlen(Cpu *c);
void hle_strcmp(Cpu *c);
void hle_strncmp(Cpu *c);
void hle_memchr(Cpu *c);

// ============================================================================
// Loads and stores with the address of the game's memory in a local
// ============================================================================
#define HLD8(a)          (*(const zlau_u8a *)(mem + (uint32_t)(a)))
#define HLD16(a)         le_ld16_off(mem, (uint32_t)(a))
#define HLD32(a)         le_ld32_off(mem, (uint32_t)(a))
#define HLD64(a)         le_ld64_off(mem, (uint32_t)(a))
#define HLDF32(a)        le_ldf32_off(mem, (uint32_t)(a))
#define HST8(a, v)       (*(zlau_u8a *)(mem + (uint32_t)(a)) = (uint8_t)(v))
#define HST16(a, v)      le_st16_off(mem, (uint32_t)(a), (uint16_t)(v))
#define HST32(a, v)      le_st32_off(mem, (uint32_t)(a), (uint32_t)(v))
#define HST64(a, v)      le_st64_off(mem, (uint32_t)(a), (uint64_t)(v))
#define HST64_LO32(a, v) le_st64_lo32_off(mem, (uint32_t)(a), (uint32_t)(v))
#define HST64_ZERO(a)    le_st64_zero_off(mem, (uint32_t)(a))
#define HSTF32(a, v)     le_stf32_off(mem, (uint32_t)(a), (float)(v))

ZLAU_ALWAYS_INLINE void turbo_v_ld_m(Cpu *c, const uint8_t *mem, int sc, int rt, uint32_t ea) {
    zlau_u32u *dst = (zlau_u32u *)c->v[rt].b;
    const uint8_t *src = mem + ea;
    if (sc == 2) {
        dst[0] = *(const zlau_u32u *)src;
        dst[1] = 0u; dst[2] = 0u; dst[3] = 0u;
    } else if (sc == 3) {
        dst[0] = *(const zlau_u32u *)src;
        dst[1] = *(const zlau_u32u *)(src + 4);
        dst[2] = 0u; dst[3] = 0u;
    } else if (sc == 4) {
        dst[0] = *(const zlau_u32u *)src;
        dst[1] = *(const zlau_u32u *)(src + 4);
        dst[2] = *(const zlau_u32u *)(src + 8);
        dst[3] = *(const zlau_u32u *)(src + 12);
    } else if (sc == 1) {
        dst[0] = 0u; dst[1] = 0u; dst[2] = 0u; dst[3] = 0u;
        *(zlau_u16u *)c->v[rt].b = *(const zlau_u16u *)src;
    } else {
        dst[0] = 0u; dst[1] = 0u; dst[2] = 0u; dst[3] = 0u;
        c->v[rt].b[0] = *src;
    }
}

ZLAU_ALWAYS_INLINE void turbo_v_st_m(Cpu *c, uint8_t *mem, int sc, int rt, uint32_t ea) {
    const zlau_u32u *src = (const zlau_u32u *)c->v[rt].b;
    uint8_t *dst = mem + ea;
    if (sc == 2) {
        *(zlau_u32u *)dst = src[0];
    } else if (sc == 3) {
        *(zlau_u32u *)dst       = src[0];
        *(zlau_u32u *)(dst + 4) = src[1];
    } else if (sc == 4) {
        *(zlau_u32u *)dst        = src[0];
        *(zlau_u32u *)(dst + 4)  = src[1];
        *(zlau_u32u *)(dst + 8)  = src[2];
        *(zlau_u32u *)(dst + 12) = src[3];
    } else if (sc == 1) {
        *(zlau_u16u *)dst = *(const zlau_u16u *)c->v[rt].b;
    } else {
        *dst = c->v[rt].b[0];
    }
}

ZLAU_ALWAYS_INLINE void turbo_v_ld1_m(Cpu *c, const uint8_t *mem, int sz, int idx, int rt, uint32_t ea) {
    const uint8_t *src = mem + ea;
    uint8_t *dst = c->v[rt].b;
    if (sz == 2) {
        ((zlau_u32u *)dst)[idx] = *(const zlau_u32u *)src;
    } else if (sz == 3) {
        zlau_u32u *d32 = (zlau_u32u *)dst + (idx << 1);
        d32[0] = *(const zlau_u32u *)src;
        d32[1] = *(const zlau_u32u *)(src + 4);
    } else if (sz == 1) {
        ((zlau_u16u *)dst)[idx] = *(const zlau_u16u *)src;
    } else {
        dst[idx] = *src;
    }
}

ZLAU_ALWAYS_INLINE void turbo_v_st1_m(Cpu *c, uint8_t *mem, int sz, int idx, int rt, uint32_t ea) {
    uint8_t *dst = mem + ea;
    const uint8_t *src = c->v[rt].b;
    if (sz == 2) {
        *(zlau_u32u *)dst = ((const zlau_u32u *)src)[idx];
    } else if (sz == 3) {
        const zlau_u32u *s32 = (const zlau_u32u *)src + (idx << 1);
        *(zlau_u32u *)dst       = s32[0];
        *(zlau_u32u *)(dst + 4) = s32[1];
    } else if (sz == 1) {
        *(zlau_u16u *)dst = ((const zlau_u16u *)src)[idx];
    } else {
        *dst = src[idx];
    }
}

ZLAU_ALWAYS_INLINE uint64_t turbo_lda8_m(const uint8_t *mem, uint64_t a) {
    uint8_t v = *(const volatile uint8_t *)(mem + (uint32_t)a);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return (uint64_t)v;
}

ZLAU_ALWAYS_INLINE uint64_t turbo_lda32_m(const uint8_t *mem, uint64_t a) {
    __asm__ volatile("" ::: "memory");
    uint32_t v = le_ld32_off(mem, (uint32_t)a);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return (uint64_t)v;
}

// ============================================================================
// Sums with floats
// ============================================================================

ZLAU_ALWAYS_INLINE float turbo_u32_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

ZLAU_ALWAYS_INLINE uint32_t turbo_f32_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

ZLAU_ALWAYS_INLINE float turbo_f32_sqrt(float a) {
    float r = turbo_sqrtf(a);
    if (__builtin_expect(r == r, 1)) return r;
    uint32_t u = turbo_f32_u32(a);
    if ((u & 0x7FFFFFFFu) > 0x7F800000u) return turbo_u32_f32(u | 0x00400000u);
    return turbo_u32_f32(0x7FC00000u);
}

static inline float turbo_f32_nan2(float a, float b) {
    uint32_t x = turbo_f32_u32(a), y = turbo_f32_u32(b);
    int xn = (x & 0x7FFFFFFFu) > 0x7F800000u;
    int yn = (y & 0x7FFFFFFFu) > 0x7F800000u;
    if (xn && !(x & 0x00400000u)) return turbo_u32_f32(x | 0x00400000u);
    if (yn && !(y & 0x00400000u)) return turbo_u32_f32(y | 0x00400000u);
    if (xn) return a;
    if (yn) return b;
    return turbo_u32_f32(0x7FC00000u);
}

ZLAU_ALWAYS_INLINE float turbo_f32_max(float a, float b) {
    if (__builtin_expect(a == a && b == b, 1)) {
        if (a > b) return a;
        if (b > a) return b;
        return turbo_u32_f32(turbo_f32_u32(a) & turbo_f32_u32(b));
    }
    return turbo_f32_nan2(a, b);
}

ZLAU_ALWAYS_INLINE float turbo_f32_min(float a, float b) {
    if (__builtin_expect(a == a && b == b, 1)) {
        if (a < b) return a;
        if (b < a) return b;
        return turbo_u32_f32(turbo_f32_u32(a) | turbo_f32_u32(b));
    }
    return turbo_f32_nan2(a, b);
}

ZLAU_ALWAYS_INLINE float turbo_f32_maxnm(float a, float b) {
    if (__builtin_expect(a == a && b == b, 1)) {
        if (a > b) return a;
        if (b > a) return b;
        return turbo_u32_f32(turbo_f32_u32(a) & turbo_f32_u32(b));
    }
    uint32_t x = turbo_f32_u32(a), y = turbo_f32_u32(b);
    int xn = (x & 0x7FFFFFFFu) > 0x7F800000u;
    int yn = (y & 0x7FFFFFFFu) > 0x7F800000u;
    if (xn && (x & 0x00400000u) && !yn) return b;
    if (yn && (y & 0x00400000u) && !xn) return a;
    return turbo_f32_nan2(a, b);
}

ZLAU_ALWAYS_INLINE float turbo_f32_minnm(float a, float b) {
    if (__builtin_expect(a == a && b == b, 1)) {
        if (a < b) return a;
        if (b < a) return b;
        return turbo_u32_f32(turbo_f32_u32(a) | turbo_f32_u32(b));
    }
    uint32_t x = turbo_f32_u32(a), y = turbo_f32_u32(b);
    int xn = (x & 0x7FFFFFFFu) > 0x7F800000u;
    int yn = (y & 0x7FFFFFFFu) > 0x7F800000u;
    if (xn && (x & 0x00400000u) && !yn) return b;
    if (yn && (y & 0x00400000u) && !xn) return a;
    return turbo_f32_nan2(a, b);
}

ZLAU_ALWAYS_INLINE uint64_t turbo_f32_cmp(float a, float b) {
    return (a == b) ? 0x60000000ull
         : (a <  b) ? 0x80000000ull
         : (a >  b) ? 0x20000000ull
                    : 0x30000000ull;
}

ZLAU_ALWAYS_INLINE uint64_t turbo_f32_toint_fast(float x, int rm, int ib, int uns) {
    // rm = 3 rounds towards 0, as a conversion in C does. What isn't a number,
    // or is too large, is dealt with before.
    float r = (rm == 3) ? x
            : (rm == 0) ? rintf(x)
            : (rm == 1) ? ceilf(x)
            : (rm == 2) ? floorf(x)
                        : roundf(x);
    if (__builtin_expect(!(r == r), 0)) return 0ull;
    if (uns) {
        if (r <= 0.0f) return 0ull;
        if (ib == 32) return (r >= 4294967296.0f) ? 0xffffffffull : (uint64_t)(uint32_t)r;
        return (r >= 18446744073709551616.0f) ? ~0ull : (uint64_t)r;
    }
    if (ib == 32) {
        if (r >= 2147483648.0f)  return 0x7fffffffull;
        if (r < -2147483648.0f)  return 0x80000000ull;
        return (uint64_t)(uint32_t)(int32_t)r;
    }
    if (r >= 9223372036854775808.0f)  return 0x7fffffffffffffffull;
    if (r < -9223372036854775808.0f)  return 0x8000000000000000ull;
    return (uint64_t)(int64_t)r;
}

ZLAU_ALWAYS_INLINE float turbo_f32_fromint_fast(uint64_t v, int ib, int uns) {
    if (uns) return (ib == 32) ? (float)(uint32_t)v : (float)v;
    return (ib == 32) ? (float)(int32_t)(uint32_t)v : (float)(int64_t)v;
}

// ============================================================================
// The most used float and vector instructions, written out in place
// ============================================================================

ZLAU_ALWAYS_INLINE void turbo_v_copy_ins_elem(Cpu *c, int sz, int d, int idx, int n, int idx2) {
    if (sz == 2) {
        ((zlau_u32u *)c->v[d].b)[idx] = ((const zlau_u32u *)c->v[n].b)[idx2];
    } else if (sz == 3) {
        const zlau_u32u *s = (const zlau_u32u *)c->v[n].b + (idx2 << 1);
        zlau_u32u *dst = (zlau_u32u *)c->v[d].b + (idx << 1);
        dst[0] = s[0]; dst[1] = s[1];
    } else if (sz == 1) {
        ((zlau_u16u *)c->v[d].b)[idx] = ((const zlau_u16u *)c->v[n].b)[idx2];
    } else {
        c->v[d].b[idx] = c->v[n].b[idx2];
    }
}

ZLAU_ALWAYS_INLINE void turbo_v_copy_dup_elem(Cpu *c, int Q, int sz, int d, int n, int idx) {
    zlau_u32u *dst = (zlau_u32u *)c->v[d].b;
    if (sz == 2) {
        uint32_t w = ((const zlau_u32u *)c->v[n].b)[idx];
        dst[0] = w; dst[1] = w;
        if (Q) { dst[2] = w; dst[3] = w; } else { dst[2] = 0u; dst[3] = 0u; }
    } else if (sz == 3) {
        const zlau_u32u *s = (const zlau_u32u *)c->v[n].b + (idx << 1);
        uint32_t w0 = s[0], w1 = s[1];
        dst[0] = w0; dst[1] = w1; dst[2] = w0; dst[3] = w1;
    } else if (sz == 1) {
        uint16_t h = ((const zlau_u16u *)c->v[n].b)[idx];
        uint32_t w = ((uint32_t)h << 16) | (uint32_t)h;
        dst[0] = w; dst[1] = w;
        if (Q) { dst[2] = w; dst[3] = w; } else { dst[2] = 0u; dst[3] = 0u; }
    } else {
        uint8_t b = c->v[n].b[idx];
        uint32_t w = (uint32_t)b * 0x01010101u;
        dst[0] = w; dst[1] = w;
        if (Q) { dst[2] = w; dst[3] = w; } else { dst[2] = 0u; dst[3] = 0u; }
    }
}

ZLAU_ALWAYS_INLINE void turbo_v_copy_scalar_dup(Cpu *c, int sz, int d, int n, int idx) {
    zlau_u32u *dst = (zlau_u32u *)c->v[d].b;
    if (sz == 2) {
        dst[0] = ((const zlau_u32u *)c->v[n].b)[idx];
        dst[1] = 0u; dst[2] = 0u; dst[3] = 0u;
    } else if (sz == 3) {
        const zlau_u32u *s = (const zlau_u32u *)c->v[n].b + (idx << 1);
        uint32_t w0 = s[0], w1 = s[1];
        dst[0] = w0; dst[1] = w1; dst[2] = 0u; dst[3] = 0u;
    } else if (sz == 1) {
        uint16_t h = ((const zlau_u16u *)c->v[n].b)[idx];
        dst[0] = 0u; dst[1] = 0u; dst[2] = 0u; dst[3] = 0u;
        *(zlau_u16u *)c->v[d].b = h;
    } else {
        uint8_t b = c->v[n].b[idx];
        dst[0] = 0u; dst[1] = 0u; dst[2] = 0u; dst[3] = 0u;
        c->v[d].b[0] = b;
    }
}

ZLAU_ALWAYS_INLINE void turbo_v_modimm(Cpu *c, int mode, int Q, int d, uint64_t imm) {
    if (mode == 0) {
        if (Q) v_set128(&c->v[d], imm, imm);
        else   v_set64(&c->v[d], imm);
    } else if (mode == 1) {
        uint64_t lo = v_get64(&c->v[d], 0) | imm;
        uint64_t hi = Q ? (v_get64(&c->v[d], 1) | imm) : 0ull;
        v_set128(&c->v[d], lo, hi);
    } else {
        uint64_t lo = v_get64(&c->v[d], 0) & ~imm;
        uint64_t hi = Q ? (v_get64(&c->v[d], 1) & ~imm) : 0ull;
        v_set128(&c->v[d], lo, hi);
    }
}

ZLAU_ALWAYS_INLINE void turbo_fp_scalar_idx_s(Cpu *c, int opc, int u, int d, int n, int m, int idx) {
    if (__builtin_expect((c->fpcr & FPCR_SLOW) == 0ull && u == 0, 1)) {
        float a  = v_getf32(&c->v[n], 0);
        float el = v_getf32(&c->v[m], idx);
        float r;
        if (opc == 9) {
            r = a * el;
        } else {
            float acc = v_getf32(&c->v[d], 0);
            r = __builtin_fmaf((opc != 1) ? -a : a, el, acc);
        }
        if (__builtin_expect(r == r, 1)) {
            hot_v_setf32(c, d, r);
            return;
        }
    }
    fp_scalar_idx_s(c, opc, u, d, n, m, idx);
}

ZLAU_ALWAYS_INLINE void turbo_fp_fromint_s(Cpu *c, int d, uint64_t v, int ib, int uns, int fbits) {
    if (__builtin_expect((c->fpcr & FPCR_RM) == 0ull && fbits == 0, 1)) {
        hot_v_setf32(c, d, turbo_f32_fromint_fast(v, ib, uns));
        return;
    }
    fp_fromint_s(c, d, v, ib, uns, fbits);
}

ZLAU_ALWAYS_INLINE void turbo_fp_op_s_ext(Cpu *c, int op, int d, int n, int m) {
    if (__builtin_expect((c->fpcr & 0x07C00000ull) == 0ull, 1)) {
        float a = v_getf32(&c->v[n], 0);
        float b = v_getf32(&c->v[m], 0);
        float r;
        if (op == FOP_MAX)        r = turbo_f32_max(a, b);
        else if (op == FOP_MIN)   r = turbo_f32_min(a, b);
        else if (op == FOP_MAXNM) r = turbo_f32_maxnm(a, b);
        else if (op == FOP_MINNM) r = turbo_f32_minnm(a, b);
        else                      r = -(a * b);
        if (__builtin_expect(r == r || op != FOP_NMUL, 1)) {
            hot_v_setf32(c, d, r);
            return;
        }
    }
    fp_op_s(c, op, d, n, m);
}

// ============================================================================
// Vector instructions done with whole numbers, without turning any bytes round
// ============================================================================

ZLAU_ALWAYS_INLINE void turbo_v_ext(Cpu *c, int Q, int imm4, int d, int n, int m) {
    const zlau_u32u *a = (const zlau_u32u *)c->v[n].b;
    const zlau_u32u *b = (const zlau_u32u *)c->v[m].b;
    zlau_u32u *dst = (zlau_u32u *)c->v[d].b;
    int w = imm4 >> 2;
    if (Q) {
        uint32_t r0 = (w == 0) ? a[0] : (w == 1) ? a[1] : (w == 2) ? a[2] : a[3];
        uint32_t r1 = (w == 0) ? a[1] : (w == 1) ? a[2] : (w == 2) ? a[3] : b[0];
        uint32_t r2 = (w == 0) ? a[2] : (w == 1) ? a[3] : (w == 2) ? b[0] : b[1];
        uint32_t r3 = (w == 0) ? a[3] : (w == 1) ? b[0] : (w == 2) ? b[1] : b[2];
        dst[0] = r0; dst[1] = r1; dst[2] = r2; dst[3] = r3;
    } else {
        uint32_t r0 = (w == 0) ? a[0] : a[1];
        uint32_t r1 = (w == 0) ? a[1] : b[0];
        dst[0] = r0; dst[1] = r1; dst[2] = 0u; dst[3] = 0u;
    }
}

ZLAU_ALWAYS_INLINE void turbo_v_permute(Cpu *c, int kind, int part, int Q, int d, int n, int m) {
    const zlau_u32u *a = (const zlau_u32u *)c->v[n].b;
    const zlau_u32u *b = (const zlau_u32u *)c->v[m].b;
    uint32_t r0, r1, r2 = 0u, r3 = 0u;
    if (kind == 3) { // lanes of two vectors by turns
        if (Q) {
            int base = part << 1;
            r0 = a[base];     r1 = b[base];
            r2 = a[base + 1]; r3 = b[base + 1];
        } else {
            r0 = a[part]; r1 = b[part];
        }
    } else if (kind == 1) { // every second lane
        if (Q) {
            r0 = a[part]; r1 = a[2 + part];
            r2 = b[part]; r3 = b[2 + part];
        } else {
            r0 = a[part]; r1 = b[part];
        }
    } else { // pairs of lanes swapped
        r0 = a[part]; r1 = b[part];
        if (Q) {
            r2 = a[2 + part]; r3 = b[2 + part];
        }
    }
    zlau_u32u *dst = (zlau_u32u *)c->v[d].b;
    dst[0] = r0; dst[1] = r1; dst[2] = r2; dst[3] = r3;
}

ZLAU_ALWAYS_INLINE void turbo_v_faux_absneg(Cpu *c, int is_neg, int Q, int d, int n) {
    const zlau_u32u *src = (const zlau_u32u *)c->v[n].b;
    zlau_u32u *dst = (zlau_u32u *)c->v[d].b;
    const uint32_t sgn = ZLAU_HOST_BE ? 0x00000080u : 0x80000000u;
    uint32_t w0 = src[0], w1 = src[1];
    if (is_neg) {
        w0 ^= sgn; w1 ^= sgn;
    } else {
        w0 &= ~sgn; w1 &= ~sgn;
    }
    if (Q) {
        uint32_t w2 = src[2], w3 = src[3];
        if (is_neg) { w2 ^= sgn; w3 ^= sgn; }
        else        { w2 &= ~sgn; w3 &= ~sgn; }
        dst[0] = w0; dst[1] = w1; dst[2] = w2; dst[3] = w3;
    } else {
        dst[0] = w0; dst[1] = w1; dst[2] = 0u; dst[3] = 0u;
    }
}

ZLAU_ALWAYS_INLINE uint32_t turbo_bin_logic32(int op, uint32_t x, uint32_t y, uint32_t z) {
    switch (op) {
    case VOP_AND: return x & y;
    case VOP_BIC: return x & ~y;
    case VOP_ORR: return x | y;
    case VOP_ORN: return x | ~y;
    case VOP_EOR: return x ^ y;
    case VOP_BSL: return (z & x) | (~z & y);
    case VOP_BIT: return (z & ~y) | (x & y);
    case VOP_BIF: return (z & y) | (x & ~y);
    default:      return 0u;
    }
}

ZLAU_ALWAYS_INLINE void turbo_v_bin_logic(Cpu *c, int op, int Q, int d, int n, int m) {
    const zlau_u32u *a = (const zlau_u32u *)c->v[n].b;
    const zlau_u32u *b = (const zlau_u32u *)c->v[m].b;
    zlau_u32u *dst = (zlau_u32u *)c->v[d].b;
    uint32_t r0 = turbo_bin_logic32(op, a[0], b[0], dst[0]);
    uint32_t r1 = turbo_bin_logic32(op, a[1], b[1], dst[1]);
    if (Q) {
        uint32_t r2 = turbo_bin_logic32(op, a[2], b[2], dst[2]);
        uint32_t r3 = turbo_bin_logic32(op, a[3], b[3], dst[3]);
        dst[0] = r0; dst[1] = r1; dst[2] = r2; dst[3] = r3;
    } else {
        dst[0] = r0; dst[1] = r1; dst[2] = 0u; dst[3] = 0u;
    }
}

ZLAU_ALWAYS_INLINE void turbo_fp_ccmp_s(Cpu *c, int cond_true, int n, int m, uint32_t nzcv_imm) {
    if (!cond_true) {
        c->nzcv = (uint64_t)nzcv_imm;
        return;
    }
    if (__builtin_expect((c->fpcr & FPCR_FZ_FAST_GUARD) == 0ull, 1)) {
        uint32_t ua = v_get32(&c->v[n], 0);
        uint32_t ub = v_get32(&c->v[m], 0);
        uint32_t ma = ua & 0x7FFFFFFFu;
        uint32_t mb = ub & 0x7FFFFFFFu;
        if (__builtin_expect((c->fpcr & FPCR_FZ) != 0ull, 0)) {
            if (ma < 0x00800000u) { ma = 0u; ua = 0u; }
            if (mb < 0x00800000u) { mb = 0u; ub = 0u; }
        }
        if (__builtin_expect(ma > 0x7F800000u || mb > 0x7F800000u, 0)) {
            c->nzcv = 0x30000000ull;
            return;
        }
        if (ua == ub || ((ma | mb) == 0u)) {
            c->nzcv = 0x60000000ull;
            return;
        }
        int32_t ka = (int32_t)(ua ^ ((uint32_t)((int32_t)ua >> 31) & 0x7FFFFFFFu));
        int32_t kb = (int32_t)(ub ^ ((uint32_t)((int32_t)ub >> 31) & 0x7FFFFFFFu));
        c->nzcv = (ka < kb) ? 0x80000000ull : 0x20000000ull;
        return;
    }
    fp_ccmp_s(c, 1, n, m, nzcv_imm);
}
