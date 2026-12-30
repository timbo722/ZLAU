// Loads and stores in the game's memory. The game has the lowest byte of a number first, the Wii U the highest, so numbers are turned round.
// Works on the Wii U and on ordinary computers (for the tests).
// GPL-3.0: see LICENSE. Not written for ZLAU first: CREDITS.md says where it is from. Changed for ZLAU in December 2026: names and comments.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// address in this program = g_guest_base + the game's address (its lower 32 bits).
// Set once at the start.
extern uint8_t *g_guest_base;
extern uint8_t *g_guest_arena;
extern size_t   g_guest_arena_size;

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
#define ZLAU_HOST_BE 1
#else
#define ZLAU_HOST_BE 0
#endif

#if defined(__GNUC__) || defined(__clang__)
#define ZLAU_ALWAYS_INLINE static __inline__ __attribute__((always_inline))
#else
#define ZLAU_ALWAYS_INLINE static inline
#endif

// A type of its own for the game's memory. It tells the compiler that a store there never changes the registers in Cpu,
// so it needn't load those again,
// but may change anything else that is read from the game's memory.
#ifdef __cplusplus
typedef struct { bool _g; } zlau_gmem_t;
#else
typedef struct { _Bool _g; } zlau_gmem_t;
#endif

// For searching for faults: stop at addresses outside the game's memory. Costs nothing if it is off.
#if defined(RECOMP_CHECK_GUEST_VA) || defined(ZLAU_CHECK_GUEST_VA)
#ifndef RECOMP_CHECK_VA_LO
#ifdef HLE_BASE
#define RECOMP_CHECK_VA_LO ((uint32_t)(HLE_BASE))
#else
#define RECOMP_CHECK_VA_LO 0x00400000u
#endif
#endif
#ifndef RECOMP_CHECK_VA_HI
#ifdef GUEST_HI
#define RECOMP_CHECK_VA_HI ((uint32_t)(GUEST_HI))
#else
#define RECOMP_CHECK_VA_HI 0x38000000u
#endif
#endif
void rt_mem_trap(uint32_t ea);
static __inline__ __attribute__((always_inline)) void recomp_check_guest_va(uint32_t ea) {
    if (__builtin_expect((uint32_t)(ea - RECOMP_CHECK_VA_LO) >= (uint32_t)(RECOMP_CHECK_VA_HI - RECOMP_CHECK_VA_LO), 0)) {
        rt_mem_trap(ea);
    }
}
#define RECOMP_GUARD_GUEST_VA(ea) recomp_check_guest_va((uint32_t)(ea))
#else
#define RECOMP_GUARD_GUEST_VA(ea) ((void)0)
#endif

ZLAU_ALWAYS_INLINE void *g_ptr(uint64_t ga) {
    return (void *)(g_guest_base + (uint32_t)ga);
}

ZLAU_ALWAYS_INLINE const void *g_cptr(uint64_t ga) {
    return (const void *)(g_guest_base + (uint32_t)ga);
}

ZLAU_ALWAYS_INLINE uint64_t g_to_guest(const void *hp) {
    return (uint64_t)(uintptr_t)((const uint8_t *)hp - g_guest_base);
}

typedef uint16_t __attribute__((aligned(1), may_alias)) zlau_u16u;
typedef uint32_t __attribute__((aligned(1), may_alias)) zlau_u32u;
typedef uint64_t __attribute__((aligned(1), may_alias)) zlau_u64u;
typedef uint8_t  __attribute__((may_alias)) zlau_u8a;

// The same with an ordinary pointer (for our own code).
ZLAU_ALWAYS_INLINE uint8_t  le_ld8(const void *p)  { return *(const zlau_u8a *)p; }
ZLAU_ALWAYS_INLINE uint16_t le_ld16(const void *p) {
    uint16_t v = *(const zlau_u16u *)p;
    return ZLAU_HOST_BE ? __builtin_bswap16(v) : v;
}
ZLAU_ALWAYS_INLINE uint32_t le_ld32(const void *p) {
    uint32_t v = *(const zlau_u32u *)p;
    return ZLAU_HOST_BE ? __builtin_bswap32(v) : v;
}
ZLAU_ALWAYS_INLINE uint64_t le_ld64(const void *p) {
#if defined(__PPC__) && !defined(__PPC64__) && ZLAU_HOST_BE
    const uint8_t *src = (const uint8_t *)p;
    uint32_t lo, hi;
    uint32_t off4 = 4u;
    __asm__ (
        "lwbrx %0, 0, %2\n\t"
        "lwbrx %1, %2, %3"
        : "=&r"(lo), "=r"(hi)
        : "b"(src), "r"(off4), "m"(*(const zlau_u64u *)src)
    );
    return ((uint64_t)hi << 32) | (uint64_t)lo;
#else
    uint64_t v = *(const zlau_u64u *)p;
    return ZLAU_HOST_BE ? __builtin_bswap64(v) : v;
#endif
}
ZLAU_ALWAYS_INLINE float le_ldf32(const void *p) {
    uint32_t u = le_ld32(p);
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}
ZLAU_ALWAYS_INLINE double le_ldf64(const void *p) {
    uint64_t u = le_ld64(p);
    double d;
    memcpy(&d, &u, sizeof d);
    return d;
}

ZLAU_ALWAYS_INLINE void le_st8(void *p, uint8_t v)   { *(zlau_u8a *)p = v; }
ZLAU_ALWAYS_INLINE void le_st16(void *p, uint16_t v) { *(zlau_u16u *)p = ZLAU_HOST_BE ? __builtin_bswap16(v) : v; }
ZLAU_ALWAYS_INLINE void le_st32(void *p, uint32_t v) { *(zlau_u32u *)p = ZLAU_HOST_BE ? __builtin_bswap32(v) : v; }
ZLAU_ALWAYS_INLINE void le_st64(void *p, uint64_t v) {
#if defined(__PPC__) && !defined(__PPC64__) && ZLAU_HOST_BE
    uint8_t *dst = (uint8_t *)p;
    uint32_t lo = (uint32_t)v;
    uint32_t hi = (uint32_t)(v >> 32);
    uint32_t off4 = 4u;
    __asm__ (
        "stwbrx %2, 0, %1\n\t"
        "stwbrx %3, %1, %4"
        : "=m"(*(zlau_u64u *)dst)
        : "b"(dst), "r"(lo), "r"(hi), "r"(off4)
    );
#else
    *(zlau_u64u *)p = ZLAU_HOST_BE ? __builtin_bswap64(v) : v;
#endif
}
ZLAU_ALWAYS_INLINE void le_stf32(void *p, float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    le_st32(p, u);
}
ZLAU_ALWAYS_INLINE void le_stf64(void *p, double d) {
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    le_st64(p, u);
}

// ============================================================================
// With a base and a distance, for translated code
// ============================================================================
// - always written out in place, never a call
// - an address the compiler knows already is worked out by it
// - the type of its own (see above)
// - "b": any register but r0, because the Wii U's instructions read r0 as the number 0 there. For 64 bits both must be so,
//   or the address of the second half would be wrong.

static __inline__ __attribute__((always_inline)) uint16_t le_ld16_off(const uint8_t *mem, uint32_t ea) {
    RECOMP_GUARD_GUEST_VA(ea);
#if defined(__PPC__) && !defined(__PPC64__) && ZLAU_HOST_BE
    if (__builtin_constant_p(ea)) {
        return le_ld16(mem + ea);
    }
    uint32_t val;
    __asm__ (
        "lhbrx %[val], %[mem], %[ea]"
        : [val]"=r"(val)
        : [mem]"b"(mem), [ea]"r"(ea), "m"(*(const zlau_gmem_t (*)[])mem)
    );
    return (uint16_t)val;
#else
    return le_ld16(mem + ea);
#endif
}

static __inline__ __attribute__((always_inline)) void le_st16_off(uint8_t *mem, uint32_t ea, uint16_t v) {
    RECOMP_GUARD_GUEST_VA(ea);
#if defined(__PPC__) && !defined(__PPC64__) && ZLAU_HOST_BE
    if (__builtin_constant_p(ea)) {
        le_st16(mem + ea, v);
        return;
    }
    __asm__ (
        "sthbrx %[val], %[mem], %[ea]"
        : "+m"(*(zlau_gmem_t (*)[])mem)
        : [mem]"b"(mem), [ea]"r"(ea), [val]"r"(v)
    );
#else
    le_st16(mem + ea, v);
#endif
}

static __inline__ __attribute__((always_inline)) uint32_t le_ld32_off(const uint8_t *mem, uint32_t ea) {
    RECOMP_GUARD_GUEST_VA(ea);
#if defined(__PPC__) && !defined(__PPC64__) && ZLAU_HOST_BE
    if (__builtin_constant_p(ea)) {
        return le_ld32(mem + ea);
    }
    uint32_t val;
    __asm__ (
        "lwbrx %[val], %[mem], %[ea]"
        : [val]"=r"(val)
        : [mem]"b"(mem), [ea]"r"(ea), "m"(*(const zlau_gmem_t (*)[])mem)
    );
    return val;
#else
    return le_ld32(mem + ea);
#endif
}

static __inline__ __attribute__((always_inline)) void le_st32_off(uint8_t *mem, uint32_t ea, uint32_t v) {
    RECOMP_GUARD_GUEST_VA(ea);
#if defined(__PPC__) && !defined(__PPC64__) && ZLAU_HOST_BE
    if (__builtin_constant_p(ea)) {
        le_st32(mem + ea, v);
        return;
    }
    __asm__ (
        "stwbrx %[val], %[mem], %[ea]"
        : "+m"(*(zlau_gmem_t (*)[])mem)
        : [mem]"b"(mem), [ea]"r"(ea), [val]"r"(v)
    );
#else
    le_st32(mem + ea, v);
#endif
}

static __inline__ __attribute__((always_inline)) float le_ldf32_off(const uint8_t *mem, uint32_t ea) {
    uint32_t u = le_ld32_off(mem, ea);
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

static __inline__ __attribute__((always_inline)) void le_stf32_off(uint8_t *mem, uint32_t ea, float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    le_st32_off(mem, ea, u);
}

static __inline__ __attribute__((always_inline)) uint64_t le_ld64_off(const uint8_t *mem, uint32_t ea) {
    RECOMP_GUARD_GUEST_VA(ea);
#if defined(__PPC__) && !defined(__PPC64__) && ZLAU_HOST_BE
    if (__builtin_constant_p(ea)) {
        return le_ld64(mem + ea);
    }
    uint32_t lo, hi, ea4;
    __asm__ (
        "lwbrx %[lo], %[mem], %[ea]\n\t"
        "addi  %[ea4], %[ea], 4\n\t"
        "lwbrx %[hi], %[mem], %[ea4]"
        : [lo]"=&r"(lo), [hi]"=r"(hi), [ea4]"=&r"(ea4)
        : [mem]"b"(mem), [ea]"b"(ea), "m"(*(const zlau_gmem_t (*)[])mem)
    );
    return ((uint64_t)hi << 32) | (uint64_t)lo;
#else
    return le_ld64(mem + ea);
#endif
}

static __inline__ __attribute__((always_inline)) void le_st64_off(uint8_t *mem, uint32_t ea, uint64_t v) {
    RECOMP_GUARD_GUEST_VA(ea);
#if defined(__PPC__) && !defined(__PPC64__) && ZLAU_HOST_BE
    if (__builtin_constant_p(ea)) {
        le_st64(mem + ea, v);
        return;
    }
    uint32_t lo = (uint32_t)v;
    uint32_t hi = (uint32_t)(v >> 32);
    uint32_t ea4;
    __asm__ (
        "stwbrx %[lo], %[mem], %[ea]\n\t"
        "addi   %[ea4], %[ea], 4\n\t"
        "stwbrx %[hi], %[mem], %[ea4]"
        : [ea4]"=&r"(ea4), "+m"(*(zlau_gmem_t (*)[])mem)
        : [mem]"b"(mem), [ea]"b"(ea), [lo]"r"(lo), [hi]"r"(hi)
    );
#else
    le_st64(mem + ea, v);
#endif
}

static __inline__ __attribute__((always_inline)) void le_st64_lo32_off(uint8_t *mem, uint32_t ea, uint32_t lo) {
    RECOMP_GUARD_GUEST_VA(ea);
#if defined(__PPC__) && !defined(__PPC64__) && ZLAU_HOST_BE
    if (__builtin_constant_p(ea)) {
        le_st32(mem + ea, lo);
        *(zlau_u32u *)(mem + ea + 4u) = 0u;
        return;
    }
    uint32_t ea4;
    uint32_t z = 0u;
    __asm__ (
        "stwbrx %[lo], %[mem], %[ea]\n\t"
        "addi   %[ea4], %[ea], 4\n\t"
        "stwx   %[z], %[mem], %[ea4]"
        : [ea4]"=&r"(ea4), "+m"(*(zlau_gmem_t (*)[])mem)
        : [mem]"b"(mem), [ea]"b"(ea), [lo]"r"(lo), [z]"r"(z)
    );
#else
    le_st64(mem + ea, (uint64_t)lo);
#endif
}

static __inline__ __attribute__((always_inline)) void le_st64_zero_off(uint8_t *mem, uint32_t ea) {
    RECOMP_GUARD_GUEST_VA(ea);
#if defined(__PPC__) && !defined(__PPC64__) && ZLAU_HOST_BE
    if (__builtin_constant_p(ea)) {
        *(zlau_u32u *)(mem + ea)      = 0u;
        *(zlau_u32u *)(mem + ea + 4u) = 0u;
        return;
    }
    uint32_t ea4;
    uint32_t z = 0u;
    __asm__ (
        "stwx %[z], %[mem], %[ea]\n\t"
        "addi %[ea4], %[ea], 4\n\t"
        "stwx %[z], %[mem], %[ea4]"
        : [ea4]"=&r"(ea4), "+m"(*(zlau_gmem_t (*)[])mem)
        : [mem]"b"(mem), [ea]"b"(ea), [z]"r"(z)
    );
#else
    le_st64(mem + ea, 0ull);
#endif
}

// The same as functions, for our own code.
ZLAU_ALWAYS_INLINE uint8_t  g_ld8(uint64_t ga)  { return le_ld8(g_cptr(ga)); }
ZLAU_ALWAYS_INLINE uint16_t g_ld16(uint64_t ga) { return le_ld16(g_cptr(ga)); }
ZLAU_ALWAYS_INLINE uint32_t g_ld32(uint64_t ga) { return le_ld32(g_cptr(ga)); }
ZLAU_ALWAYS_INLINE uint64_t g_ld64(uint64_t ga) { return le_ld64(g_cptr(ga)); }
ZLAU_ALWAYS_INLINE float    g_ldf32(uint64_t ga){ return le_ldf32(g_cptr(ga)); }

ZLAU_ALWAYS_INLINE void g_st8(uint64_t ga, uint8_t v)   { le_st8(g_ptr(ga), v); }
ZLAU_ALWAYS_INLINE void g_st16(uint64_t ga, uint16_t v) { le_st16(g_ptr(ga), v); }
ZLAU_ALWAYS_INLINE void g_st32(uint64_t ga, uint32_t v) { le_st32(g_ptr(ga), v); }
ZLAU_ALWAYS_INLINE void g_st64(uint64_t ga, uint64_t v) { le_st64(g_ptr(ga), v); }
ZLAU_ALWAYS_INLINE void g_stf32(uint64_t ga, float v)   { le_stf32(g_ptr(ga), v); }

ZLAU_ALWAYS_INLINE void g_read(void *dst, uint64_t ga, size_t n) { memcpy(dst, g_cptr(ga), n); }
ZLAU_ALWAYS_INLINE void g_write(uint64_t ga, const void *src, size_t n) { memcpy(g_ptr(ga), src, n); }
ZLAU_ALWAYS_INLINE void g_zero(uint64_t ga, size_t n) { memset(g_ptr(ga), 0, n); }
