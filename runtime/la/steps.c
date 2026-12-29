// The end of a physics step, in an order that is safe when the helpers really run beside the main thread.
//
// For every step the game makes a small job inside its physics world (+0xc8) that a helper runs when the step is over: it fetches the results, sets
// "done" (+0x1d8) and wakes the main thread. After that the helper lets go of the job, which wipes it. On the Switch the helpers share a core with the main
// thread, with the same priority, so the main thread can't go on before the helper has finished with the job. Here they have cores of their own: the
// main thread could already have made the next step's job in the same place, and that one was wiped. The next helper then found a job without an owner.
// So here "done" is said after the wiping. The world's lock (+0x1e0) is held from the one to the other, as it is while the game's own function runs.
//
// ZLAU_STEPS=0: the game's own order. ZLAU_TEST_STEPS=n: wait n microseconds between the two, to see what happens.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "steps.h"
#include "guest_memory.h"
#include "hle.h"
#include "kernel.h"
#include "os.h"
#include <stdio.h>
#include <stdlib.h>

enum { RUN = 0x90d0f80, RELEASE = 0x90d1070, LOCK = 0x94353d0, UNLOCK = 0x94353e0, TELL_ALL = 0x94353f0 };      // game 1.0.1
static RecompFunc game_run;
static uint64_t test_wait;
static uint32_t n_run, n_released, n_new;                       // n_new: the job was a new one already (somebody counts on it)
static struct { volatile uint32_t job; const void *thread; } ending[16];       // jobs that ran and are not wiped yet (one for each world: at most 4 so far)

static uint64_t method(CPU *c, uint64_t object, uint32_t at, uint64_t a, uint64_t b) { return hle_call(c, g_ld64(g_ld64(object) + at), object, a, b, 0); }
static void say_done(CPU *c, uint64_t world) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    g_st8(world + 0x1D8, 1);
    hle_call(c, TELL_ALL, world + 0x200, 0, 0, 0);
    hle_call(c, UNLOCK, world + 0x1E0, 0, 0, 0);
}
static void run(CPU *c) {
    os_add(&n_run, 1);
    uint64_t job = c->x[0], world = g_ld64(job + 0x28);
    hle_call(c, LOCK, world + 0x1E0, 0, 0, 0);
    uint64_t scene = g_ld64(g_ld64(world + 0xB0));
    method(c, scene, 0x338, 0, 0);
    method(c, scene, 0x1F0, 1, 0);
    if (g_ld8(world + 0x208)) method(c, scene, 0x2C8, 1, 1);
    method(c, scene, 0x340, 0, 0);
    for (unsigned i = 0; i < sizeof ending / sizeof *ending; i++) {
        uint32_t none = 0;
        if (!__atomic_compare_exchange_n(&ending[i].job, &none, (uint32_t)job, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) continue;
        ending[i].thread = c->thread;
        return;
    }
    say_done(c, world);                                         // (no place left: in the game's order)
}
static void release(CPU *c) {
    uint64_t job = c->x[0], world = g_ld64(job + 0x28);
    if (test_wait) os_sleep_ns(test_wait);
    os_add(&n_released, 1);
    if (g_ld32(job + 0x20) && os_add(&n_new, 1) < 20) printf("steps: LET GO OF A NEW JOB at %#x, %u count on it\n", (unsigned)job, (unsigned)g_ld32(job + 0x20));
    hle_call(c, g_ld64(g_ld64(job)), job, 0, 0, 0);             // wipes it
    for (unsigned i = 0; i < sizeof ending / sizeof *ending; i++) {
        if (ending[i].job != (uint32_t)job || ending[i].thread != c->thread) continue;
        ending[i].thread = NULL;
        __atomic_store_n(&ending[i].job, 0, __ATOMIC_SEQ_CST);
        say_done(c, world);
        return;
    }
}
static void own_run(CPU *c) { os_add(&n_run, 1); game_run(c); }
void steps_say(void) { printf("steps: %u ended, %u let go of, %u of these new ones\n", (unsigned)n_run, (unsigned)n_released, (unsigned)n_new); }

void steps_init(void) {
    const char *own = getenv("ZLAU_STEPS"), *wait = getenv("ZLAU_TEST_STEPS");
    if (wait) test_wait = (uint64_t)atoi(wait) * 1000;
    game_run = recomp_lookup(RUN);
    // are these the functions that are meant?
    if (!game_run || !hle_is(RUN, 0xB0, 0xd64afbfc) || !hle_is(RELEASE, 12, 0x53c2153e)) {
        printf("steps: not the functions that were expected, left to the game\n");
        return;
    }
    bool game = own && *own == '0';
    if (game && !wait) return;
    hle_replace(RUN, game ? own_run : run);
    hle_replace(RELEASE, release);
    if (game || wait) printf("steps: %s order, %u us between\n", game ? "the game's own" : "the safe", (unsigned)(test_wait / 1000));
}
