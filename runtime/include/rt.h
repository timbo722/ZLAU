// What the parts of the runtime share, and where things lie in the game's memory.
// GPL-3.0: see LICENSE. Not written for ZLAU first: CREDITS.md says where it is from. Changed for ZLAU in December 2026:
// the places are for Link's Awakening, and only what the translated code and
// simd_ops.c need is kept (the original loader, kernel and graphics are not used).
#pragma once
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "cpu.h"

// ---- Where things lie, for Link's Awakening 1.0.1 (ZLAU). Every address fits in 32 bits.
// The program files sit at the addresses ZLAA uses, so its lists of functions can be used as they are. The areas the
// runtime hands out (thread areas, shared memory, stacks, heap) are in runtime/la/kernel.h.
#define GUEST_LO       0x08000000ull

// ---- the tables of functions, one for each part of the game
typedef struct GameLibModule {
    const char      *name;
    uint64_t         base;
    uint64_t         size;
    const uint32_t  *fn_addrs;   // 32-bit addresses, so the table takes half the memory
    const GuestFn   *fn_ptrs;
    uint32_t         fn_count;
} GameLibModule;

// ---- runtime/la/dispatch.c: calls whose function a thread doesn't remember
void     rt_dispatch_miss(Cpu *c);
typedef struct KThread KThread;

// ---- small things
#if (defined(__GNUC__) || defined(__clang__)) && !defined(__APPLE__) && !defined(ZLAU_NO_HOT_SECTION)
#define ZLAU_HOT __attribute__((section(".text.hot")))
#else
#define ZLAU_HOT
#endif

// The unused place x[31] remembers one more call. It lies next to x[30] and the stack pointer,
// so the processor has it at hand anyway.
typedef struct __attribute__((may_alias)) CpuDcacheSlot {
    void    *dcache;
    uint32_t dcache_mask;
} CpuDcacheSlot;

#if defined(UINTPTR_MAX) && (UINTPTR_MAX == 0xFFFFFFFFu)
_Static_assert(sizeof(CpuDcacheSlot) == sizeof(((Cpu *)0)->x[31]), "CpuDcacheSlot must fit in unused Cpu::x[31]");
#define CPU_HAS_INLINE_DCACHE 1
ZLAU_ALWAYS_INLINE CpuDcacheSlot *cpu_dcache_slot(Cpu *c) {
    return (CpuDcacheSlot *)(void *)&c->x[31];
}
#else
#define CPU_HAS_INLINE_DCACHE 0
#endif
