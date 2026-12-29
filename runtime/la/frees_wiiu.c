// The game's own memory manager stops the program when something is given back that is not in use ("debug break"). Here that is said in the
// log instead, with who had the piece before, and the game goes on: the manager has changed nothing by then, so the second return is skipped.
// It doesn't notice this with small pieces that a thread keeps for itself: those would then be given out twice. So every return is checked here, too.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "main_wiiu.h"
#include "guest_memory.h"
#include "hle.h"
#include "kernel.h"
#include "nvn/nvn.h"
#include "os.h"
#include "recomp_runtime.h"
#include <coreinit/atomic.h>
#include <coreinit/core.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The last pieces given out and back: what, by which thread, when, and who called whom (addresses in this program, from the inside out)
enum { DEPTH = 12, EVENTS = 1 << 14 };
typedef struct { uint32_t at, what, size, tick, from[DEPTH]; } Piece;
static Piece *events;
static uint32_t n_events, told, given, resized;
static RecompFunc allocate, release, resize;
static uint32_t manager;                                        // where StandardAllocator::Allocate is: the manager's functions stand before it

static void callers(uint32_t *from) {
    const OSThread *t = OSGetCurrentThread();
    uint32_t sp = (uint32_t)__builtin_frame_address(0), end = (uint32_t)t->stackStart, n = 0;
    for (uint32_t up = *(const uint32_t *)sp; n < DEPTH && up > sp && up + 8 <= end && !(up & 3); sp = up, up = *(const uint32_t *)up) from[n++] = ((const uint32_t *)up)[1];
    while (n < DEPTH) from[n++] = 0;
}
static void note(char what, uint32_t at, uint32_t size) {
    if (!events) return;
    Piece *e = &events[os_add(&n_events, 1) & (EVENTS - 1)];
    e->at = 0;
    e->what = (uint32_t)what << 24 | OSGetCoreId() << 16 | (kthread_current()->id & 0xFFFF); e->size = size; e->tick = (uint32_t)OSGetSystemTick();
    callers(e->from);
    e->at = at;
}
// Which pieces are in use: a bit for every 16 bytes (the manager gives out nothing smaller), in parts of 8 KiB for each MiB, made when first needed.
static volatile uint32_t *parts[1024];                           // (all of the real memory is in the first GiB)
static volatile uint32_t *word(uint32_t at, bool add) {
    uint32_t k = (at - ASPACE_BASE) >> 20;
    if (k >= sizeof parts / sizeof *parts || (at & 15)) return NULL;
    volatile uint32_t *p = parts[k];
    if (!p) {
        if (!add || !(p = calloc(1, 8192))) return NULL;
        if (!OSCompareAndSwapAtomic((volatile uint32_t *)&parts[k], 0, (uint32_t)p)) { free((void *)p); p = parts[k]; }
    }
    return p + ((at & 0xFFFFF) >> 9);
}
static bool change(volatile uint32_t *w, uint32_t bit, bool set) {      // what the bit was before
    for (;;) {
        uint32_t was = *w;
        if (OSCompareAndSwapAtomic(w, was, set ? was | bit : was & ~bit)) return was & bit;
    }
}
static void in_use(uint32_t at) { volatile uint32_t *w = word(at, true); if (w) change(w, 1u << (at >> 4 & 31), true); }
static bool give_back(uint32_t at) { volatile uint32_t *w = word(at, false); return !w || change(w, 1u << (at >> 4 & 31), false); }      // false: it was given back already
static void say(const Piece *e, uint32_t now) {
    printf("  %s %#x, %u bytes, thread %u, core %u, %d us before; from", e->what >> 24 == 'a' ? "given out" : e->what >> 24 == 'r' ? "made another size" : "given back", (unsigned)e->at, (unsigned)e->size,
           (unsigned)(e->what & 0xFFFF), (unsigned)(e->what >> 16 & 0xFF), (int)OSTicksToMicroseconds((int32_t)(now - e->tick)));
    for (int i = 0; i < DEPTH && e->from[i]; i++) printf(" %x", (unsigned)e->from[i]);
    printf("\n");
}

static uint32_t test_at;
static void on_free(Cpu *c);
static void test(Cpu *c) {                                      // ZLAU_TEST_FREES=n: give something back twice on purpose, at the n-th piece
    uint64_t saved[31], heap = c->x[0];
    memcpy(saved, c->x, sizeof saved);
    test_at = 0;
    c->x[1] = 48; c->x[2] = 16;
    allocate(c);
    uint64_t at = c->x[0];
    note('a', (uint32_t)at, 48); in_use((uint32_t)at);
    printf("frees: test with %#x\n", (unsigned)at);
    for (int i = 0; i < 2; i++) { c->x[0] = heap; c->x[1] = at; on_free(c); }
    memcpy(c->x, saved, sizeof saved);
}
static void on_allocate(Cpu *c) {
    if (test_at && n_events > test_at) test(c);
    uint32_t size = c->x32[1].lo;
    allocate(c);
    if (c->x32[0].lo) { note('a', c->x32[0].lo, size); in_use(c->x32[0].lo); os_add(&given, 1); }
}
static void twice(uint32_t at, uint32_t from);
static void on_free(Cpu *c) {
    uint32_t at = c->x32[1].lo;
    if (at) {
        if (!give_back(at)) { twice(at, c->x32[30].lo); return; }
        note('f', at, 0);                                       // (before: from then on another thread may get it)
    }
    release(c);
}
static void on_resize(Cpu *c) {
    uint32_t size = c->x32[2].lo, was = c->x32[1].lo;
    if (was) { note('f', was, 0); give_back(was); }
    resize(c);
    if (c->x32[0].lo) { note('r', c->x32[0].lo, size); in_use(c->x32[0].lo); os_add(&resized, 1); }
    else if (was && size) in_use(was);                          // (no room: it still has the old one)
}
static void twice(uint32_t at, uint32_t from) {
    uint32_t now = (uint32_t)OSGetSystemTick(), last = n_events;
    if (os_add(&told, 1) >= 40) return;
    Piece here = { at, (uint32_t)'f' << 24 | OSGetCoreId() << 16 | (kthread_current()->id & 0xFFFF), 0, now, { 0 } };
    callers(here.from);
    printf("GIVEN BACK TWICE: %#x (the game's %#x), picture %u, %u pieces so far\n", (unsigned)at, (unsigned)from, (unsigned)nvn_frame_count(), (unsigned)last);
    say(&here, now);
    for (uint32_t k = 1, n = 0; events && k <= EVENTS && k <= last && n < 10; k++) {
        const Piece *e = &events[(last - k) & (EVENTS - 1)];
        if (e->at == at) { say(e, now); n++; }
    }
}
static void on_break(Cpu *c) {
    uint32_t from = c->x32[30].lo;
    if (from < manager && from + 0xA000 > manager) { twice(c->x32[1].lo, from); return; }
    fprintf(stderr, "\nthe game's own check failed at %#x\n", (unsigned)from);
    kernel_dump_state();
    exit(1);
}

void frees_begin(void) {
    static const struct { const char *name; HleFunc fn; RecompFunc *was; } want[] = {
        { "_ZN2nn3mem17StandardAllocator8AllocateEmm", on_allocate, &allocate },
        { "_ZN2nn3mem17StandardAllocator4FreeEPv", on_free, &release },
        { "_ZN2nn3mem17StandardAllocator10ReallocateEPvm", on_resize, &resize },
    };
    manager = (uint32_t)hle_symbol(want[0].name);
    if (!manager) { printf("frees: the memory manager was not found\n"); return; }
    hle_replace_symbol("nnmem_nlib_debug_break", on_break);
    const char *s = getenv("ZLAU_FREES");
    if (s && *s == '1') events = calloc(EVENTS, sizeof *events);     // ZLAU_FREES=1: with the list of who
    if ((s = getenv("ZLAU_TEST_FREES"))) test_at = (uint32_t)atoi(s);
    for (size_t i = 0; i < sizeof want / sizeof *want; i++) {
        uint32_t at = (uint32_t)hle_symbol(want[i].name);
        *want[i].was = recomp_override(at);                     // what is there now: arena.c's, or
        if (!*want[i].was) *want[i].was = recomp_lookup(at);    // the game's own
        if (*want[i].was) hle_replace(at, want[i].fn);
    }
    if (events) printf("frees: noting who%s\n", test_at ? ", with a test" : "");
}
void frees_say(void) { if (events) printf("heap: the game took %u pieces, made %u another size and gave %u back so far\n", (unsigned)given, (unsigned)resized, (unsigned)(n_events - given - 2 * resized)); }
