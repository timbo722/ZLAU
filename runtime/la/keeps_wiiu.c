// See keeps.h: which functions return with other values in x19 to x29 or the stack pointer than they were called with.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "cpu.h"
#include "keeps.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct { uint32_t at, which, times; } found[256];
static volatile uint32_t n_found, n_checked;

/* ZLAU_JUNK=1: every function also finds nonsense in x19 to x28 and has to leave it there. What still reads its caller's goes wrong
   at once. Not in rtld, whose first function gets the thread there, and not in two pieces of the system library
   that do read them. ZLAU_JUNK=2: in x30 (the return address) too, except in the movie player, where movie.c looks at it. */
static int junk = -1;
#define JUNK(i) (0xbad0bad0bad00000ull + (i))
static int with_junk(uint32_t at) { return junk > 0 && at >= 0x8004000 && at != 0xb2028bc && at != 0xb202a04; }

void keeps_begin(Keeps *k, void *cpu, unsigned at) {
    Cpu *c = cpu;
    if (junk < 0) { const char *e = getenv("ZLAU_JUNK"); junk = e ? atoi(e) : 0; printf("keeps: %s junk\n", junk ? "with" : "without"); }
    k->cpu = cpu;
    k->at = at;
    memcpy(k->x, &c->x[19], sizeof k->x);
    k->sp = c->sp;
    if (with_junk(at)) for (int i = 0; i < 10; i++) c->x[19 + i] = JUNK(i);
    if (with_junk(at) && junk == 2 && (at < 0x8911000 || at >= 0x891a000)) c->x[30] = JUNK(30);
}
/* Would it notice? One made-up function that changes x20: has to be reported as 0x1 with 0x2 */
static void try_it(void) {
    static Cpu t;
    Keeps k;
    keeps_begin(&k, &t, 1);
    t.x[20]++;
    keeps_end(&k);
}
void keeps_end(Keeps *k) {
    Cpu *c = k->cpu;
    uint32_t which = 0;
    if (with_junk(k->at)) {                                       // (still the nonsense? then the caller's again)
        for (int i = 0; i < 10; i++) {
            uint64_t was = k->x[i];
            if (c->x[19 + i] != JUNK(i)) which |= 1u << i;
            c->x[19 + i] = was;
        }
    }
    uint32_t n = __atomic_add_fetch(&n_checked, 1, __ATOMIC_RELAXED);
    if (n == 1000) try_it();
    if ((n & 0xffffff) == 0 || n == 1u << 20) keeps_report();
    if (!which && !memcmp(k->x, &c->x[19], sizeof k->x) && k->sp == c->sp) return;
    for (int i = 0; i < 11; i++) if (k->x[i] != c->x[19 + i]) which |= 1u << i;
    if (k->sp != c->sp) which |= 1u << 11;
    for (uint32_t i = 0; i < n_found; i++) if (found[i].at == k->at) { found[i].which |= which; found[i].times++; return; }
    uint32_t i = __atomic_fetch_add(&n_found, 1, __ATOMIC_RELAXED);
    if (i >= 256) { n_found = 256; return; }
    found[i].at = k->at; found[i].which = which; found[i].times = 1;
    printf("keeps: %#x returns with others: %#x (bit 0: x19 ... bit 10: x29, bit 11: the stack pointer)\n", k->at, (unsigned)which);
}
void keeps_report(void) {
    printf("keeps: %u million returns looked at (this counter starts again after 4,295), %u functions don't keep them\n", (unsigned)(n_checked / 1000000), (unsigned)n_found);
    for (uint32_t i = 0; i < n_found && i < 256; i++) printf("keeps:   %#x: %#x, %u times\n", (unsigned)found[i].at, (unsigned)found[i].which, (unsigned)found[i].times);
}
