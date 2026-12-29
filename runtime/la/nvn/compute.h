// What a compute shader turned into C by tools/m6/compute.py needs. In game memory the lowest byte comes first: ld32/st32 turn numbers round where the machine has it the other way.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#ifndef COMPUTE_H
#define COMPUTE_H
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t cs_uint;
typedef struct { const uint8_t *mem;            // where the game's memory starts
    uint32_t first[64][4];                      // block 0: row 32 the groups, 33 + n where buffer n of constants is, 49 + n other buffer n
    const uint8_t *block[14]; uint32_t size[14]; } ComputeIn;    // the buffers of constants themselves
typedef void ComputeFn(const ComputeIn *in, uint32_t x, uint32_t y, uint32_t z);       // one group
typedef struct { uint64_t hash; ComputeFn *run; } ComputeEntry;
extern const ComputeEntry compute_table[];      // (made by compute.py; ends with an empty one)
extern const int compute_count;

static inline uint32_t cs_ld(const void *p) { uint32_t v; __builtin_memcpy(&v, p, 4);
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    v = __builtin_bswap32(v);
#endif
    return v; }
static inline void cs_st(void *p, uint32_t v) {
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    v = __builtin_bswap32(v);
#endif
    __builtin_memcpy(p, &v, 4); }
static inline uint32_t cs_block(const ComputeIn *in, int n, uint32_t at) { return at + 4 <= in->size[n] ? cs_ld(in->block[n] + at) : 0; }
static inline uint32_t cs_fu(float x) { uint32_t v; __builtin_memcpy(&v, &x, 4); return v; }
static inline float cs_uf(uint32_t x) { float v; __builtin_memcpy(&v, &x, 4); return v; }
static inline uint32_t cs_uu(uint32_t x) { return x; }
static inline float cs_ff(float x) { return x; }
#define as_u(x) _Generic((x), float: cs_fu, default: cs_uu)(x)
#define as_f(x) _Generic((x), float: cs_ff, default: cs_uf)(x)
static inline int32_t cs_int(float x) { return x != x ? 0 : x >= 2147483520.0f ? 2147483520 : x <= -2147483648.0f ? INT32_MIN : (int32_t)x; }     // towards 0, kept in range
static inline uint32_t cs_unsigned(float x) { return x != x || x <= 0 ? 0 : x >= 4294967040.0f ? 4294967040u : (uint32_t)x; }
static inline uint32_t cs_umin(uint32_t a, uint32_t b) { return a < b ? a : b; }
static inline uint32_t cs_umax(uint32_t a, uint32_t b) { return a > b ? a : b; }
static inline float fmin_(float a, float b) { return a != a ? b : b != b ? a : a < b ? a : b; }
static inline float fmax_(float a, float b) { return a != a ? b : b != b ? a : a > b ? a : b; }
static inline float saturate(float x) { return x != x ? 0 : x < 0 ? 0 : x > 1 ? 1 : x; }
static inline float inversesqrt(float x) { return 1.0f / sqrtf(x); }
static inline float exp2_(float x) { return exp2f(x); }
#endif
