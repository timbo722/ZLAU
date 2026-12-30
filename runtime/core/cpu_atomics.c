// 64-bit sums with flags, products and quotients, and numbers that several cores change at the same time.
// For the Wii U (its processor has 32 bits and the highest byte of a number first) and for ordinary computers.
// GPL-3.0: see LICENSE. Not written for ZLAU first: CREDITS.md says where it is from. Changed for ZLAU in December 2026: safe when
// several cores share memory (a flaw of the Wii U's processor), and 64-bit numbers without the system's locks.
#include <stdint.h>

#include "cpu.h"
#include "rt.h"

extern uint32_t g_simd_arena_size;
extern void (*g_simd_oob_log)(uint32_t kind, uint32_t ea, uint64_t pc, uint64_t lr);

static inline int atomic_ea_ok(uint64_t a, uint32_t sz) {
    if (__builtin_expect((uint32_t)(a >> 32) != 0u, 0)) return 0;
    return (uint32_t)((uint32_t)a - (uint32_t)GUEST_LO) <= (g_simd_arena_size - sz);
}

#if defined(__GNUC__) && !defined(__clang__)
#define ATOMIC_COLD_ATTR __attribute__((noinline, cold, noipa))
#define ATOMIC_NOINL_ATTR __attribute__((noinline, noipa))
#else
#define ATOMIC_COLD_ATTR __attribute__((noinline, cold))
#define ATOMIC_NOINL_ATTR __attribute__((noinline))
#endif

static void ATOMIC_COLD_ATTR atomic_oob_report(const Cpu *c, uint32_t kind, uint32_t ea) {
    if (g_simd_oob_log) g_simd_oob_log(kind, ea, c ? c->pc : 0ull, c ? c->x[30] : 0ull);
}

// ---- 8, 16 and 32 bits: with the processor's own pair of instructions. The first loads (lwarx), the second (stwcx.) stores only if no other
// core has stored there meanwhile. The first of the two registers in them must be 0: Cemu 2.6 translates it wrongly otherwise.
// Locks are only used for 64 bits, for addresses that are not a multiple of the size,
// and on ordinary computers.
extern void rt_atomic_lock(uint32_t bucket);
extern void rt_atomic_unlock(uint32_t bucket);

static inline uint32_t atomic_bucket(uint64_t a) {
    return ((uint32_t)a >> 3) & 63u;
}

#ifdef __WIIU__
// A load that has to be done before all that follows. This way is much faster on the Wii U
// than its instruction for waiting until all loads and stores are done.
static inline uint8_t ppc_ld8_acq(const uint8_t *p) {
    uint32_t v;
    __asm__ __volatile__(
        "lbz  %0, 0(%1)\n\t"
        "cmpw 0, %0, %0\n\t"
        "bne- 0, 1f\n\t"
        "1: isync"
        : "=&r"(v)
        : "b"(p), "m"(*(const volatile uint8_t *)p)
        : "cc", "memory"
    );
    return (uint8_t)v;
}

static inline uint16_t ppc_ld16_le_acq(const uint8_t *p) {
    uint32_t v;
    __asm__ __volatile__(
        "lhbrx %0, 0, %1\n\t"
        "cmpw  0, %0, %0\n\t"
        "bne-  0, 1f\n\t"
        "1: isync"
        : "=&r"(v)
        : "r"(p), "m"(*(const volatile uint16_t *)p)
        : "cc", "memory"
    );
    return (uint16_t)v;
}

static inline uint32_t ppc_ld32_le_acq(const uint8_t *p) {
    uint32_t v;
    __asm__ __volatile__(
        "lwbrx %0, 0, %1\n\t"
        "cmpw  0, %0, %0\n\t"
        "bne-  0, 1f\n\t"
        "1: isync"
        : "=&r"(v)
        : "r"(p), "m"(*(const volatile uint32_t *)p)
        : "cc", "memory"
    );
    return v;
}

static inline void ppc_st8_rel(uint8_t *p, uint8_t v) {
    __asm__ __volatile__("lwsync" ::: "memory");
    *(volatile uint8_t *)p = v;
}

static inline void ppc_st16_le_rel(uint8_t *p, uint16_t v) {
    uint32_t u = (uint32_t)v;
    __asm__ __volatile__(
        "lwsync\n\t"
        "sthbrx %1, 0, %2"
        : "=m"(*(volatile uint16_t *)p)
        : "r"(u), "r"(p)
        : "memory"
    );
}

static inline void ppc_st32_le_rel(uint8_t *p, uint32_t v) {
    __asm__ __volatile__(
        "lwsync\n\t"
        "stwbrx %1, 0, %2"
        : "=m"(*(volatile uint32_t *)p)
        : "r"(v), "r"(p)
        : "memory"
    );
}

// 8 bits: done as a part of the 32 bits around them.
// 0: stored, 1: another core was faster (as ARM64 has it).
static inline uint32_t ppc_stx8_le(uint8_t *p, uint8_t exp_val, uint8_t new_val) {
    volatile uint32_t *wptr = (volatile uint32_t *)((uintptr_t)p & ~(uintptr_t)3u);
    uint32_t shift = (3u - (uint32_t)((uintptr_t)p & 3u)) * 8u;
    uint32_t mask  = 0xFFu << shift;
    uint32_t exp_m = (uint32_t)exp_val << shift;
    uint32_t new_m = (uint32_t)new_val << shift;
    uint32_t got, tmp, fail;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %4\n\t"
        "   and    %1, %0, %5\n\t"
        "   cmpw   %1, %6\n\t"
        "   bne-   2f\n\t"
        "   andc   %1, %0, %5\n\t"
        "   or     %1, %1, %7\n\t"
        "   dcbst  0, %4\n\t"      // ZLAU: the Wii U CPU needs this before every stwcx. (a flaw between its cores)
        "   stwcx. %1, 0, %4\n\t"
        "   bne-   1b\n\t"
        "   isync\n\t"
        "   li     %2, 0\n\t"
        "   b      3f\n\t"
        "2: li     %2, 1\n\t"
        "3:"
        : "=&r"(got), "=&r"(tmp), "=&r"(fail), "+m"(*wptr)
        : "r"(wptr), "r"(mask), "r"(exp_m), "r"(new_m)
        : "cc", "memory"
    );
    return fail;
}

// 16 bits: done as a part of the 32 bits around them.
// p must be even. 0: stored, 1: there was another number.
static inline uint32_t ppc_stx16_le(uint8_t *p, uint16_t exp_le, uint16_t new_le) {
    volatile uint32_t *wptr = (volatile uint32_t *)((uintptr_t)p & ~(uintptr_t)3u);
    uint32_t shift = (2u - (uint32_t)((uintptr_t)p & 2u)) * 8u;
    uint32_t mask  = 0xFFFFu << shift;
    uint32_t exp_m = (uint32_t)__builtin_bswap16(exp_le) << shift;
    uint32_t new_m = (uint32_t)__builtin_bswap16(new_le) << shift;
    uint32_t got, tmp, fail;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %4\n\t"
        "   and    %1, %0, %5\n\t"
        "   cmpw   %1, %6\n\t"
        "   bne-   2f\n\t"
        "   andc   %1, %0, %5\n\t"
        "   or     %1, %1, %7\n\t"
        "   dcbst  0, %4\n\t"      // ZLAU: the Wii U CPU needs this before every stwcx. (a flaw between its cores)
        "   stwcx. %1, 0, %4\n\t"
        "   bne-   1b\n\t"
        "   isync\n\t"
        "   li     %2, 0\n\t"
        "   b      3f\n\t"
        "2: li     %2, 1\n\t"
        "3:"
        : "=&r"(got), "=&r"(tmp), "=&r"(fail), "+m"(*wptr)
        : "r"(wptr), "r"(mask), "r"(exp_m), "r"(new_m)
        : "cc", "memory"
    );
    return fail;
}

// 32 bits.
// p must be a multiple of 4. 0: stored, 1: there was another number.
static inline uint32_t ppc_stx32_le(uint8_t *p, uint32_t exp_le, uint32_t new_le) {
    volatile uint32_t *wptr = (volatile uint32_t *)p;
    uint32_t exp_be = __builtin_bswap32(exp_le);
    uint32_t new_be = __builtin_bswap32(new_le);
    uint32_t got, fail;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %3\n\t"
        "   cmpw   %0, %4\n\t"
        "   bne-   2f\n\t"
        "   dcbst  0, %3\n\t"      // ZLAU: the Wii U CPU needs this before every stwcx. (a flaw between its cores)
        "   stwcx. %5, 0, %3\n\t"
        "   bne-   1b\n\t"
        "   isync\n\t"
        "   li     %1, 0\n\t"
        "   b      3f\n\t"
        "2: li     %1, 1\n\t"
        "3:"
        : "=&r"(got), "=&r"(fail), "+m"(*wptr)
        : "r"(wptr), "r"(exp_be), "r"(new_be)
        : "cc", "memory"
    );
    return fail;
}

// ---- ZLAU: 64-bit atomics without the console's mutexes, which took a fifth of the game's main thread.
// Reading: lfd of an aligned address reads all 8 bytes at once. Writing: stfd, one writer at a time (a small lock per bucket),
// so a reader never sees half of a value.
static struct { volatile uint32_t taken; uint32_t pad[7]; } spin[64] __attribute__((aligned(32)));
extern void rt_atomic_pause(void);                              // sleeps for a moment
static ATOMIC_NOINL_ATTR void spin_wait(volatile uint32_t *l) {
    // The owner may be a less important thread that this one interrupted: then only sleeping lets it finish.
    for (int k = 0; *l; k++) if (k >= 100) { rt_atomic_pause(); k = 0; }
}
static inline volatile uint32_t *spin_lock(uint32_t bucket) {
    volatile uint32_t *l = &spin[bucket].taken;
    for (;;) {
        uint32_t got;
        __asm__ __volatile__(
            "1: lwarx  %0, 0, %2\n\t"
            "   cmpwi  %0, 0\n\t"
            "   bne-   2f\n\t"
            "   dcbst  0, %2\n\t"
            "   stwcx. %3, 0, %2\n\t"
            "   bne-   1b\n\t"
            "   isync\n\t"
            "2:"
            : "=&r"(got), "+m"(*l) : "r"(l), "r"(1u) : "cc", "memory");
        if (__builtin_expect(!got, 1)) return l;
        spin_wait(l);
    }
}
// Keeps writes in order. This processor has no lwsync (it does a full sync, far slower), and its loads are done before a later write leaves.
#define EIEIO() __asm__ __volatile__("eieio" ::: "memory")
static inline void spin_unlock(volatile uint32_t *l) {
    EIEIO();
    *l = 0;
}
typedef union { double d; uint8_t b[8]; } Raw64;
uint32_t g_atomics_careful;                                     // set by check_wiiu.c if this machine reads the 8 bytes in two parts: lock then too
static inline uint64_t ppc_ld64_le_acq(const uint8_t *p) {
    Raw64 r;
    if (__builtin_expect(g_atomics_careful, 0)) {
        volatile uint32_t *l = spin_lock(((uint32_t)(uintptr_t)p >> 3) & 63u);
        uint64_t v = le_ld64(p);
        spin_unlock(l);
        return v;
    }
    __asm__ __volatile__("lfd%U1%X1 %0, %1\n\tisync" : "=d"(r.d) : "m"(*(const volatile double *)p) : "memory");
    return le_ld64(r.b);
}
static inline void ppc_st64_le(uint8_t *p, uint64_t v) {
    Raw64 r;
    le_st64(r.b, v);
    __asm__ __volatile__("stfd%U0%X0 %1, %0" : "=m"(*(volatile double *)p) : "d"(r.d));
}
static inline uint32_t ppc_low_cas(uint8_t *p, uint32_t was, uint32_t to) {     // both as they lie in memory; 0: written
    uint32_t got, fail;
    __asm__ __volatile__(
        "1: lwarx  %0, 0, %3\n\t"
        "   cmpw   %0, %4\n\t"
        "   bne-   2f\n\t"
        "   dcbst  0, %3\n\t"
        "   stwcx. %5, 0, %3\n\t"
        "   bne-   1b\n\t"
        "   isync\n\t"
        "   li     %1, 0\n\t"
        "   b      3f\n\t"
        "2: li     %1, 1\n\t"
        "3:"
        : "=&r"(got), "=&r"(fail), "+m"(*(volatile uint32_t *)p) : "r"(p), "r"(was), "r"(to) : "cc", "memory");
    return fail;
}
// Counting (rc64) doesn't take the lock when only the low half changes, which is nearly always. So whoever has the lock writes a change of only
// the low half in the same way, and none gets lost. A count whose high half changes too goes to or from -1: nobody else uses the object then.
static inline uint32_t ppc_stx64_le(uint8_t *p, uint64_t expected, uint64_t v) {
    volatile uint32_t *l = spin_lock(((uint32_t)(uintptr_t)p >> 3) & 63u);
    uint32_t fail = 1u;
    if (le_ld64(p) == expected) {
        EIEIO();                                                // what was written before is seen before this
        if ((uint32_t)(expected >> 32) == (uint32_t)(v >> 32)) fail = ppc_low_cas(p, __builtin_bswap32((uint32_t)expected), __builtin_bswap32((uint32_t)v));
        else { ppc_st64_le(p, v); fail = 0u; }
    }
    spin_unlock(l);
    return fail;
}
static inline void ppc_stl64_le(uint8_t *p, uint64_t v) {
    volatile uint32_t *l = spin_lock(((uint32_t)(uintptr_t)p >> 3) & 63u);
    EIEIO();
    ppc_st64_le(p, v);
    spin_unlock(l);
}
#define ALIGNED64(p) __builtin_expect(((uintptr_t)(p) & 7u) == 0u, 1)
#endif

// ---- The rare cases (other addresses) are functions of their own,
// so that the usual ones stay short.
#ifdef __WIIU__
#define ATOMIC_SLOW_ATTR ATOMIC_COLD_ATTR
#else
#define ATOMIC_SLOW_ATTR ATOMIC_NOINL_ATTR
#endif

static uint64_t ATOMIC_COLD_ATTR atomic_ldx_oob(Cpu *c, uint32_t kind, uint32_t ea) {
    atomic_oob_report(c, kind, ea);
    c->excl_addr = ~0ull;
    return 0ull;
}

static uint32_t ATOMIC_COLD_ATTR atomic_stx_oob(Cpu *c, uint32_t kind, uint32_t ea) {
    atomic_oob_report(c, kind, ea);
    return 1u;
}

static uint64_t ATOMIC_COLD_ATTR atomic_lda_oob(Cpu *c, uint32_t kind, uint32_t ea) {
    atomic_oob_report(c, kind, ea);
    return 0ull;
}

static uint64_t ATOMIC_SLOW_ATTR ldx16_locked(Cpu *c, uint32_t a32) {
    uint8_t *p = c->mem + a32;
    uint32_t b = atomic_bucket((uint64_t)a32);
    rt_atomic_lock(b);
    uint16_t v = le_ld16(p);
    rt_atomic_unlock(b);
    c->excl_addr = (uint64_t)a32;
    c->excl_val = v;
    return v;
}

static uint64_t ATOMIC_SLOW_ATTR ldx32_locked(Cpu *c, uint32_t a32) {
    uint8_t *p = c->mem + a32;
    uint32_t b = atomic_bucket((uint64_t)a32);
    rt_atomic_lock(b);
    uint32_t v = le_ld32(p);
    rt_atomic_unlock(b);
    c->excl_addr = (uint64_t)a32;
    c->excl_val = v;
    return v;
}

static uint32_t ATOMIC_SLOW_ATTR stx16_locked(Cpu *c, uint32_t a32, uint32_t v32) {
    uint8_t *p = c->mem + a32;
    uint32_t b = atomic_bucket((uint64_t)a32);
    rt_atomic_lock(b);
    uint32_t fail = 1u;
    if (le_ld16(p) == (uint16_t)c->excl_val) {
        le_st16(p, (uint16_t)v32);
        fail = 0u;
    }
    rt_atomic_unlock(b);
    return fail;
}

static uint32_t ATOMIC_SLOW_ATTR stx32_locked(Cpu *c, uint32_t a32, uint32_t v32) {
    uint8_t *p = c->mem + a32;
    uint32_t b = atomic_bucket((uint64_t)a32);
    rt_atomic_lock(b);
    uint32_t fail = 1u;
    if (le_ld32(p) == (uint32_t)c->excl_val) {
        le_st32(p, v32);
        fail = 0u;
    }
    rt_atomic_unlock(b);
    return fail;
}

static uint32_t ATOMIC_NOINL_ATTR stx64_locked(Cpu *c, uint32_t a32, uint64_t v) {
    uint32_t b = atomic_bucket((uint64_t)a32);
    uint8_t *p = c->mem + a32;
    rt_atomic_lock(b);
    uint32_t fail = 1u;
    if (le_ld64(p) == c->excl_val) {
        le_st64(p, v);
        fail = 0u;
    }
    rt_atomic_unlock(b);
    return fail;
}

static void ATOMIC_SLOW_ATTR stl16_locked(Cpu *c, uint32_t a32, uint32_t v32) {
    uint8_t *p = c->mem + a32;
    uint32_t b = atomic_bucket((uint64_t)a32);
    rt_atomic_lock(b);
    le_st16(p, (uint16_t)v32);
    rt_atomic_unlock(b);
}

static void ATOMIC_SLOW_ATTR stl32_locked(Cpu *c, uint32_t a32, uint32_t v32) {
    uint8_t *p = c->mem + a32;
    uint32_t b = atomic_bucket((uint64_t)a32);
    rt_atomic_lock(b);
    le_st32(p, v32);
    rt_atomic_unlock(b);
}

// ---- "load, change, store if nobody was faster" (LDXR/STXR), and loads and stores that keep their order (LDAR/STLR)

ZLAU_HOT uint64_t ldx8(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 1u), 0)) return atomic_ldx_oob(c, 1u, (uint32_t)a);
    uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    uint8_t v = ppc_ld8_acq(p);
#else
    uint32_t b = atomic_bucket(a);
    rt_atomic_lock(b);
    uint8_t v = *(const volatile uint8_t *)p;
    rt_atomic_unlock(b);
#endif
    c->excl_addr = a;
    c->excl_val = v;
    return v;
}

uint64_t ldx16(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 2u), 0)) return atomic_ldx_oob(c, 2u, (uint32_t)a);
    uint32_t a32 = (uint32_t)a;
#ifdef __WIIU__
    uint8_t *p = c->mem + a32;
    if (__builtin_expect(((uintptr_t)p & 1u) == 0u, 1)) {
        uint16_t v = ppc_ld16_le_acq(p);
        c->excl_addr = (uint64_t)a32;
        c->excl_val = v;
        return v;
    }
#endif
    return ldx16_locked(c, a32);
}

ZLAU_HOT uint64_t ldx32(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 4u), 0)) return atomic_ldx_oob(c, 4u, (uint32_t)a);
    uint32_t a32 = (uint32_t)a;
#ifdef __WIIU__
    uint8_t *p = c->mem + a32;
    if (__builtin_expect(((uintptr_t)p & 3u) == 0u, 1)) {
        uint32_t v = ppc_ld32_le_acq(p);
        c->excl_addr = (uint64_t)a32;
        c->excl_val = v;
        return v;
    }
#endif
    return ldx32_locked(c, a32);
}

uint64_t ldx64(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 8u), 0)) return atomic_ldx_oob(c, 8u, (uint32_t)a);
#ifdef __WIIU__
    if (ALIGNED64(c->mem + (uint32_t)a)) {
        uint64_t got = ppc_ld64_le_acq(c->mem + (uint32_t)a);
        c->excl_addr = a;
        c->excl_val = got;
        return got;
    }
#endif
    uint32_t b = atomic_bucket(a);
    rt_atomic_lock(b);
    uint64_t v = le_ld64(c->mem + (uint32_t)a);
    rt_atomic_unlock(b);
    c->excl_addr = a;
    c->excl_val = v;
    return v;
}

ZLAU_HOT uint32_t stx8(Cpu *c, uint64_t a, uint64_t v) {
    if (c->excl_addr != a) return 1u;
    c->excl_addr = ~0ull;
    if (__builtin_expect(!atomic_ea_ok(a, 1u), 0)) return atomic_stx_oob(c, 0x101u, (uint32_t)a);
    uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    return ppc_stx8_le(p, (uint8_t)c->excl_val, (uint8_t)v);
#else
    uint32_t b = atomic_bucket(a);
    volatile uint8_t *vp = (volatile uint8_t *)p;
    rt_atomic_lock(b);
    uint32_t fail = 1u;
    if (*vp == (uint8_t)c->excl_val) {
        *vp = (uint8_t)v;
        fail = 0u;
    }
    rt_atomic_unlock(b);
    return fail;
#endif
}

uint32_t stx16(Cpu *c, uint64_t a, uint64_t v) {
    if (c->excl_addr != a) return 1u;
    c->excl_addr = ~0ull;
    if (__builtin_expect(!atomic_ea_ok(a, 2u), 0)) return atomic_stx_oob(c, 0x102u, (uint32_t)a);
    uint32_t a32 = (uint32_t)a;
#ifdef __WIIU__
    uint8_t *p = c->mem + a32;
    if (__builtin_expect(((uintptr_t)p & 1u) == 0u, 1)) {
        return ppc_stx16_le(p, (uint16_t)c->excl_val, (uint16_t)v);
    }
#endif
    return stx16_locked(c, a32, (uint32_t)v);
}

ZLAU_HOT uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) {
    if (c->excl_addr != a) return 1u;
    c->excl_addr = ~0ull;
    if (__builtin_expect(!atomic_ea_ok(a, 4u), 0)) return atomic_stx_oob(c, 0x104u, (uint32_t)a);
    uint32_t a32 = (uint32_t)a;
#ifdef __WIIU__
    uint8_t *p = c->mem + a32;
    if (__builtin_expect(((uintptr_t)p & 3u) == 0u, 1)) {
        return ppc_stx32_le(p, (uint32_t)c->excl_val, (uint32_t)v);
    }
#endif
    return stx32_locked(c, a32, (uint32_t)v);
}

uint32_t stx64(Cpu *c, uint64_t a, uint64_t v) {
    if (c->excl_addr != a) return 1u;
    c->excl_addr = ~0ull;
    if (__builtin_expect(!atomic_ea_ok(a, 8u), 0)) return atomic_stx_oob(c, 0x108u, (uint32_t)a);
#ifdef __WIIU__
    if (ALIGNED64(c->mem + (uint32_t)a)) return ppc_stx64_le(c->mem + (uint32_t)a, c->excl_val, v);
#endif
    return stx64_locked(c, (uint32_t)a, v);
}

// ---- ZLAU: add 1 or -1 to a 64-bit number in one go; the result is what it was. (tools/m5/atomics.py puts these calls in.)
static uint64_t ATOMIC_NOINL_ATTR rc64_slowly(uint8_t *mem, uint32_t a, int32_t d) {
#ifdef __WIIU__
    uint8_t *p = mem + a;
    if (ALIGNED64(p)) for (;;) {
        uint64_t v = ppc_ld64_le_acq(p);
        if (!ppc_stx64_le(p, v, v + (uint64_t)(int64_t)d)) return v;
    }
#endif
    Cpu c;
    c.mem = mem;
    for (;;) {
        uint64_t v = ldx64(&c, a);
        if (!stx64(&c, a, v + (uint64_t)(int64_t)d)) return v;
    }
}
ZLAU_HOT uint64_t rc64(uint8_t *mem, uint32_t a, int32_t d) {
#ifdef __WIIU__
    uint8_t *p = mem + a;
    if (__builtin_expect(((uintptr_t)p & 7u) == 0u && a - (uint32_t)GUEST_LO <= g_simd_arena_size - 8u, 1)) {
        uint32_t end = d > 0 ? 0xFFFFFFFFu : 0u, low, t, u;        // from here the high half changes, too
        EIEIO();
        __asm__ __volatile__(
            "1: lwarx  %0, 0, %4\n\t"
            "   cmpw   %0, %5\n\t"
            "   beq-   2f\n\t"
            "   rotlwi %1, %0, 8\n\t"                          // the other byte order
            "   rlwimi %1, %0, 24, 0, 7\n\t"
            "   rlwimi %1, %0, 24, 16, 23\n\t"
            "   mr     %0, %1\n\t"
            "   add    %1, %1, %6\n\t"
            "   rotlwi %2, %1, 8\n\t"
            "   rlwimi %2, %1, 24, 0, 7\n\t"
            "   rlwimi %2, %1, 24, 16, 23\n\t"
            "   dcbst  0, %4\n\t"
            "   stwcx. %2, 0, %4\n\t"
            "   bne-   1b\n\t"
            "   isync\n\t"
            "2:"
            : "=&r"(low), "=&r"(t), "=&r"(u), "+m"(*(volatile uint32_t *)p) : "r"(p), "r"(end), "r"(d) : "cc", "memory");
        if (__builtin_expect(low != end, 1)) return (uint64_t)__builtin_bswap32(*(volatile uint32_t *)(p + 4)) << 32 | low;
    }
#endif
    return rc64_slowly(mem, a, d);
}
ZLAU_HOT void g_rc64(Cpu *c, uint32_t r) {                      // registers: the address, before, after, whether it failed (never); taking away?
    int32_t d = r >> 20 ? -1 : 1;
    uint64_t v = rc64(c->mem, c->x32[r & 31u].lo, d);
    c->x[r >> 5 & 31u] = v;
    c->x[r >> 10 & 31u] = v + (uint64_t)(int64_t)d;
    c->x[r >> 15 & 31u] = 0;
    c->excl_addr = ~0ull;
}

ZLAU_HOT uint64_t lda8(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 1u), 0)) return atomic_lda_oob(c, 1u, (uint32_t)a);
    const uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    return ppc_ld8_acq(p);
#else
    uint8_t v = *(const volatile uint8_t *)p;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return v;
#endif
}

uint64_t lda16(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 2u), 0)) return atomic_lda_oob(c, 2u, (uint32_t)a);
    const uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)p & 1u) == 0u, 1)) {
        return ppc_ld16_le_acq(p);
    }
#endif
    uint16_t v = le_ld16(p);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return v;
}

ZLAU_HOT uint64_t lda32(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 4u), 0)) return atomic_lda_oob(c, 4u, (uint32_t)a);
    const uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)p & 3u) == 0u, 1)) {
        return ppc_ld32_le_acq(p);
    }
#endif
    uint32_t v = le_ld32(p);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return v;
}

uint64_t lda64(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 8u), 0)) return atomic_lda_oob(c, 8u, (uint32_t)a);
#ifdef __WIIU__
    if (ALIGNED64(c->mem + (uint32_t)a)) return ppc_ld64_le_acq(c->mem + (uint32_t)a);
#endif
    uint32_t b = atomic_bucket(a);
    rt_atomic_lock(b);
    uint64_t v = le_ld64(c->mem + (uint32_t)a);
    rt_atomic_unlock(b);
    return v;
}

ZLAU_HOT void stl8(Cpu *c, uint64_t a, uint64_t v) {
    if (__builtin_expect(!atomic_ea_ok(a, 1u), 0)) { atomic_oob_report(c, 0x101u, (uint32_t)a); return; }
    uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    ppc_st8_rel(p, (uint8_t)v);
#else
    uint32_t b = atomic_bucket(a);
    rt_atomic_lock(b);
    *(volatile uint8_t *)p = (uint8_t)v;
    rt_atomic_unlock(b);
#endif
}

void stl16(Cpu *c, uint64_t a, uint64_t v) {
    if (__builtin_expect(!atomic_ea_ok(a, 2u), 0)) { atomic_oob_report(c, 0x102u, (uint32_t)a); return; }
    uint32_t a32 = (uint32_t)a;
#ifdef __WIIU__
    uint8_t *p = c->mem + a32;
    if (__builtin_expect(((uintptr_t)p & 1u) == 0u, 1)) {
        ppc_st16_le_rel(p, (uint16_t)v);
        return;
    }
#endif
    stl16_locked(c, a32, (uint32_t)v);
}

ZLAU_HOT void stl32(Cpu *c, uint64_t a, uint64_t v) {
    if (__builtin_expect(!atomic_ea_ok(a, 4u), 0)) { atomic_oob_report(c, 0x104u, (uint32_t)a); return; }
    uint32_t a32 = (uint32_t)a;
#ifdef __WIIU__
    uint8_t *p = c->mem + a32;
    if (__builtin_expect(((uintptr_t)p & 3u) == 0u, 1)) {
        ppc_st32_le_rel(p, (uint32_t)v);
        return;
    }
#endif
    stl32_locked(c, a32, (uint32_t)v);
}

void stl64(Cpu *c, uint64_t a, uint64_t v) {
    if (__builtin_expect(!atomic_ea_ok(a, 8u), 0)) { atomic_oob_report(c, 0x108u, (uint32_t)a); return; }
#ifdef __WIIU__
    if (ALIGNED64(c->mem + (uint32_t)a)) { ppc_stl64_le(c->mem + (uint32_t)a, v); return; }
#endif
    uint32_t b = atomic_bucket(a);
    rt_atomic_lock(b);
    le_st64(c->mem + (uint32_t)a, v);
    rt_atomic_unlock(b);
}

// ---- sums that set the flags

ZLAU_HOT uint64_t adds64(Cpu *c, uint64_t a, uint64_t b) {
    uint64_t r = a + b;
    c->nzcv = MKFLAGS((uint32_t)(r >> 63), r == 0ull, r < a, (uint32_t)(((a ^ r) & (b ^ r)) >> 63));
    return r;
}

ZLAU_HOT uint64_t subs64(Cpu *c, uint64_t a, uint64_t b) {
    uint64_t r = a - b;
    c->nzcv = MKFLAGS((uint32_t)(r >> 63), r == 0ull, a >= b, (uint32_t)(((a ^ b) & (a ^ r)) >> 63));
    return r;
}

ZLAU_HOT uint32_t adds32(Cpu *c, uint32_t a, uint32_t b) {
    uint32_t r = a + b;
    c->nzcv = MKFLAGS(r >> 31, r == 0u, r < a, ((a ^ r) & (b ^ r)) >> 31);
    return r;
}

ZLAU_HOT uint32_t subs32(Cpu *c, uint32_t a, uint32_t b) {
    uint32_t r = a - b;
    c->nzcv = MKFLAGS(r >> 31, r == 0u, a >= b, ((a ^ b) & (a ^ r)) >> 31);
    return r;
}

ZLAU_HOT uint64_t logic64(Cpu *c, uint64_t r) {
    c->nzcv = MKFLAGS((uint32_t)(r >> 63), r == 0ull, 0u, 0u);
    return r;
}

ZLAU_HOT uint32_t logic32(Cpu *c, uint32_t r) {
    c->nzcv = MKFLAGS(r >> 31, r == 0u, 0u, 0u);
    return r;
}

uint64_t adc64(Cpu *c, uint64_t a, uint64_t b) {
    return a + b + (uint64_t)FLAG_C(c);
}

uint64_t sbc64(Cpu *c, uint64_t a, uint64_t b) {
    return a + ~b + (uint64_t)FLAG_C(c);
}

uint64_t adcs64(Cpu *c, uint64_t a, uint64_t b) {
    uint64_t cin = (uint64_t)FLAG_C(c);
    uint64_t r = a + b + cin;
    uint32_t carry = cin ? (r <= a) : (r < a);
    c->nzcv = MKFLAGS((uint32_t)(r >> 63), r == 0ull, carry, (uint32_t)(((a ^ r) & (b ^ r)) >> 63));
    return r;
}

uint64_t sbcs64(Cpu *c, uint64_t a, uint64_t b) {
    return adcs64(c, a, ~b);
}

uint32_t adc32(Cpu *c, uint32_t a, uint32_t b) {
    return a + b + FLAG_C(c);
}

uint32_t sbc32(Cpu *c, uint32_t a, uint32_t b) {
    return a + ~b + FLAG_C(c);
}

uint32_t adcs32(Cpu *c, uint32_t a, uint32_t b) {
    uint32_t cin = FLAG_C(c);
    uint32_t r = a + b + cin;
    uint32_t carry = cin ? (r <= a) : (r < a);
    c->nzcv = MKFLAGS(r >> 31, r == 0u, carry, ((a ^ r) & (b ^ r)) >> 31);
    return r;
}

uint32_t sbcs32(Cpu *c, uint32_t a, uint32_t b) {
    return adcs32(c, a, ~b);
}

// ---- the upper half of a 64 x 64 bit product

uint64_t umulh64(uint64_t a, uint64_t b) {
    uint64_t a0 = (uint32_t)a, a1 = a >> 32;
    uint64_t b0 = (uint32_t)b, b1 = b >> 32;
    uint64_t p00 = a0 * b0;
    uint64_t p01 = a0 * b1;
    uint64_t p10 = a1 * b0;
    uint64_t p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    return p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}

uint64_t smulh64(uint64_t a, uint64_t b) {
    uint64_t hi = umulh64(a, b);
    if ((int64_t)a < 0) hi -= b;
    if ((int64_t)b < 0) hi -= a;
    return hi;
}

// ---- bits in reverse order, and quotients as ARM64 has them (anything divided by 0 is 0)

uint32_t rbit32(uint32_t v) {
    v = ((v >> 1) & 0x55555555u) | ((v & 0x55555555u) << 1);
    v = ((v >> 2) & 0x33333333u) | ((v & 0x33333333u) << 2);
    v = ((v >> 4) & 0x0f0f0f0fu) | ((v & 0x0f0f0f0fu) << 4);
    return __builtin_bswap32(v);
}

uint64_t rbit64(uint64_t v) {
    return ((uint64_t)rbit32((uint32_t)v) << 32) | (uint64_t)rbit32((uint32_t)(v >> 32));
}

uint64_t udiv64(uint64_t a, uint64_t b) {
    return b ? (a / b) : 0ull;
}

uint32_t udiv32(uint32_t a, uint32_t b) {
    return b ? (a / b) : 0u;
}

uint64_t sdiv64(uint64_t a, uint64_t b) {
    if (!b) return 0ull;
    if ((int64_t)a == INT64_MIN && (int64_t)b == -1) return a;
    return (uint64_t)((int64_t)a / (int64_t)b);
}

uint32_t sdiv32(uint32_t a, uint32_t b) {
    if (!b) return 0u;
    if ((int32_t)a == INT32_MIN && (int32_t)b == -1) return a;
    return (uint32_t)((int32_t)a / (int32_t)b);
}
