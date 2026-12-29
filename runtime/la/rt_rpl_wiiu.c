// zlau_rt.rpl: what the libraries of translated game code call (see rt_rpl.h). Built with simd_ops.c, cpu_atomics.c, leaf.c.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "rt_rpl.h"
#include "kernel.h"

static RtHooks h;
uint32_t g_simd_arena_size;
void (*g_simd_oob_log)(uint32_t kind, uint32_t ea, uint64_t pc, uint64_t lr);

void zlau_rt_set_hooks(const RtHooks *hooks) {
    h = *hooks;
    g_simd_arena_size = h.arena_size;
    g_simd_oob_log = h.oob_log;
}
void rt_dispatch_miss(Cpu *c) { h.dispatch_miss(c); }
void rt_dispatch(Cpu *c) {
    KThreadHead *t = c->thread;
    if (t && t->dcache && !(c->pc >> 32)) {
        uint32_t a = (uint32_t)c->pc;
        DispatchCacheEntry *e = &t->dcache[dcache_hash(a, t->dcache_mask)];
        if (e[0].addr == a) { e[0].fn(c); return; }
        if (e[1].addr == a) { e[1].fn(c); return; }
    }
    h.dispatch_miss(c);
}
void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) { h.svc(c, imm, pc); }
void rt_udf(Cpu *c, uint64_t pc) { h.udf(c, pc); __builtin_unreachable(); }
void rt_brk(Cpu *c, uint32_t imm, uint64_t pc) { h.brk(c, imm, pc); __builtin_unreachable(); }
uint64_t rt_ticks(void) { return h.ticks(); }
int rt_hook(Cpu *c, uint64_t site) { return h.hook(c, site); }
void *rt_setjmp_slot(Cpu *c, uint64_t buf) { return h.setjmp_slot(c, buf); }
void rt_setjmp_save(Cpu *c, uint64_t buf) { h.setjmp_save(c, buf); }
void rt_atomic_lock(uint32_t bucket) { h.atomic_lock(bucket); }
void rt_atomic_unlock(uint32_t bucket) { h.atomic_unlock(bucket); }
