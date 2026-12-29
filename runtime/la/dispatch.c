// From a guest address to the C function made from it, and the small helpers translated code calls.
// How the per-thread cache is filled is not ZLAU's own design (see CREDITS.md); the rest is.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "recomp_runtime.h"
#include "kernel.h"
#include "links.h"
#include "interpret.h"
#include <stdio.h>

uint8_t *g_guest_base, *g_guest_arena;
size_t g_guest_arena_size;
uint32_t g_simd_arena_size;
void (*g_simd_oob_log)(uint32_t kind, uint32_t ea, uint64_t pc, uint64_t lr);
RecompFunc (*recomp_override)(uint64_t addr);

#define MAX_GAMELIB_PARTS 16
static const GameLibModule *parts[MAX_GAMELIB_PARTS];
static int nparts;
void dispatch_register(const GameLibModule *part) {
    if (nparts == MAX_GAMELIB_PARTS) { fprintf(stderr, "dispatch: too many parts\n"); exit(1); }
    parts[nparts++] = part;
}

static int find(const GameLibModule *m, uint32_t addr) {    // the last function starting at or before addr
    uint32_t lo = 0, hi = m->fn_count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (m->fn_addrs[mid] <= addr) lo = mid + 1; else hi = mid;
    }
    return (int)lo - 1;
}

RecompFunc recomp_lookup(uint64_t addr) {
    if (addr >> 32) return NULL;
    // What was found lately, for all threads: part and number in one word, so that nobody sees half of an entry.
    static uint32_t found[4096];
    uint32_t *f = &found[((uint32_t)addr >> 2 ^ (uint32_t)addr >> 14) & 4095], was = __atomic_load_n(f, __ATOMIC_RELAXED);
    if (was) {
        const GameLibModule *m = parts[(was >> 28) - 1];
        if (m->fn_addrs[was & 0xFFFFFFF] == (uint32_t)addr) return m->fn_ptrs[was & 0xFFFFFFF];
    }
    for (int p = 0; p < nparts; p++) {
        int k = find(parts[p], (uint32_t)addr);
        if (k >= 0 && parts[p]->fn_addrs[k] == (uint32_t)addr) {
            if (p < 15) __atomic_store_n(f, (uint32_t)(p + 1) << 28 | (uint32_t)k, __ATOMIC_RELAXED);
            return parts[p]->fn_ptrs[k];
        }
    }
    return NULL;
}

uint32_t dispatch_function_at(uint32_t pc) {
    uint32_t best = 0;
    for (int p = 0; p < nparts; p++) {
        int k = find(parts[p], pc);
        if (k >= 0 && parts[p]->fn_addrs[k] > best) best = parts[p]->fn_addrs[k];
    }
    return best;
}

// The game's modules look some functions up on first use: the first entry of a module's jump table
//   keep two registers;  work out a place;  load the address that is there;  jump to it
// passes the work to the game's linker. The translator doesn't see these as functions, so: by hand.
static bool plt_first_entry(Cpu *c, uint32_t a) {
    if (a < 0x08000000 || a >= 0x0BA32000 || (a & 3) || g_ld32(a) != 0xA9BF7BF0) return false;
    uint32_t adrp = g_ld32(a + 4), ldr = g_ld32(a + 8);
    if ((adrp & 0x9F00001F) != 0x90000010 || (ldr & 0xFFC003FF) != 0xF9400211) return false;
    int32_t pages = (int32_t)(((adrp >> 5 & 0x7FFFF) << 2 | (adrp >> 29 & 3)) << 11) >> 11;
    uint32_t at = (a & ~0xFFFu) + (uint32_t)pages * 4096 + (ldr >> 10 & 0xFFF) * 8;
    links_first_use();
    uint32_t found = g_ld32(c->x[16]);                       // x16: the place the address was read from
    if (found != a && recomp_lookup(found)) {                // (it is no longer rtld's to look up)
        c->pc = found;
        rt_dispatch_miss(c);
        return true;
    }
    c->sp -= 16;
    g_st64(c->sp, c->x[16]);
    g_st64(c->sp + 8, c->x[30]);
    c->x[16] = at;
    c->x[17] = g_ld64(at);
    recomp_call_addr(c, c->x[17]);
    return true;
}

bool dispatch_knows(uint32_t a) { return (recomp_override && recomp_override(a)) || recomp_lookup(a); }

uint32_t dispatch_misses;                                   // about how many (threads may count over each other)
void rt_dispatch_miss(Cpu *c) {
    dispatch_misses++;
    uint64_t a = c->pc;
    static uint32_t absent[1024];                           // functions that were looked for before and are not there
    uint32_t *seen = &absent[((uint32_t)a >> 2 ^ (uint32_t)a >> 12) & 1023];
    if (__atomic_load_n(seen, __ATOMIC_RELAXED) == a && a) { interpret(c); return; }
    GuestFn fn = recomp_override ? recomp_override(a) : NULL;
    if (!fn) fn = recomp_lookup(a);
    if (!fn && plt_first_entry(c, (uint32_t)a)) return;
    if (!fn && interpret_can(a)) {
        __atomic_store_n(seen, (uint32_t)a, __ATOMIC_RELAXED);
        interpret(c);
        return;
    }
    if (!fn) {
        fprintf(stderr, "\ndispatch: call to %#llx, where there is no function (from %#llx)\n", (unsigned long long)a,
                (unsigned long long)c->x[30]);
        kernel_dump_state();
        exit(1);
    }
    KThreadHead *t = c->thread;
    if (t && t->dcache) {
        DispatchCacheEntry *e = &t->dcache[dcache_hash((uint32_t)a, t->dcache_mask)];
        e[1] = e[0];                                        // the older of the two goes
        e[0].addr = 0;
        e[0].fn = fn;
        e[0].addr = (uint32_t)a;
    }
    fn(c);
}

void rt_dispatch(Cpu *c) {
    KThreadHead *t = c->thread;
    if (t && t->dcache && !(c->pc >> 32)) {
        uint32_t a = (uint32_t)c->pc;
        DispatchCacheEntry *e = &t->dcache[dcache_hash(a, t->dcache_mask)];
        if (e[0].addr == a) { e[0].fn(c); return; }
        if (e[1].addr == a) { e[1].fn(c); return; }
    }
    rt_dispatch_miss(c);
}

// Replacements are put in before the game starts, when no thread has cached anything.
void dispatch_forget(uint64_t addr) { (void)addr; }

int rt_hook(Cpu *c, uint64_t site) { (void)c; (void)site; return 0; }
uint64_t rt_ticks(void) { return os_ticks_19m2(); }

void rt_brk(Cpu *c, uint32_t imm, uint64_t pc) {
    fprintf(stderr, "\nthe game hit a BRK %#x at %#llx (it checks that this never happens)\n", (unsigned)imm, (unsigned long long)pc);
    c->pc = pc;
    kernel_dump_state();
    exit(1);
}
void rt_udf(Cpu *c, uint64_t pc) {
    fprintf(stderr, "\nundefined instruction at %#llx\n", (unsigned long long)pc);
    c->pc = pc;
    kernel_dump_state();
    exit(1);
}

// ---- setjmp: the C jmp_buf lives here, found by thread and the guest's own buffer address
#define JMP_SLOTS 256
typedef struct { jmp_buf jb; Cpu *cpu; uint64_t buf, sp; uint64_t x[31]; uint8_t v[8][8]; } JmpSlot;
static JmpSlot *jmp[JMP_SLOTS];
static OsMutex jmp_lock = OS_MUTEX_INIT;
static JmpSlot *jmp_find(Cpu *c, uint64_t buf, int make) {
    JmpSlot *s = NULL;
    os_lock(&jmp_lock);
    int k = 0;
    for (; k < JMP_SLOTS && jmp[k]; k++) if (jmp[k]->cpu == c && jmp[k]->buf == buf) { s = jmp[k]; break; }
    if (!s && make) {
        // a slot whose frame is gone (its stack is below ours) can be used again
        for (int i = 0; i < k && !s; i++) if (jmp[i]->cpu == c && jmp[i]->sp < c->sp) s = jmp[i];
        if (!s && k < JMP_SLOTS) s = jmp[k] = calloc(1, sizeof *s);
        if (!s) { fprintf(stderr, "setjmp: no room\n"); exit(1); }
        s->cpu = c; s->buf = buf;
    }
    os_unlock(&jmp_lock);
    return s;
}
void *rt_setjmp_slot(Cpu *c, uint64_t buf) { return &jmp_find(c, buf, 1)->jb; }
void rt_setjmp_save(Cpu *c, uint64_t buf) {
    JmpSlot *s = jmp_find(c, buf, 1);
    memcpy(s->x, c->x, sizeof s->x);
    s->sp = c->sp;
    for (int i = 0; i < 8; i++) memcpy(s->v[i], c->v[8 + i].b, 8);
}
static void guest_longjmp(Cpu *c) {
    JmpSlot *s = jmp_find(c, c->x[0], 0);
    uint32_t value = (uint32_t)c->x[1];
    if (!s) { fprintf(stderr, "longjmp: buffer %#llx was never set\n", (unsigned long long)c->x[0]); kernel_dump_state(); exit(1); }
    memcpy(c->x + 19, s->x + 19, 12 * 8);
    c->sp = s->sp;
    for (int i = 0; i < 8; i++) memcpy(c->v[8 + i].b, s->v[i], 8);
    c->x[0] = value ? value : 1;
    longjmp(s->jb, 1);
}
void hle_longjmp(Cpu *c) { guest_longjmp(c); }
void hle__longjmp(Cpu *c) { guest_longjmp(c); }
