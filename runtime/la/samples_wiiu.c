// What the cores are doing: on each core a thread that comes before all others wakes up 1,000 times a second and notes which
// thread of the game it interrupted, and for the main thread also where. See main_wiiu.h.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "main_wiiu.h"
#include "os.h"
#include "timing.h"
#include "kernel.h"
#include "nvn/nvn.h"
#include <stdlib.h>
#include <string.h>
#include <coreinit/core.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <stdio.h>

#define MAX (2 * 200000)
static uint32_t *pairs;
static volatile uint32_t n_pairs;
static volatile bool stop;
static OSThread *main_thread, lookers[3];
static struct { OSThread *t; uint32_t n; } seen[3][64];
static uint32_t total[3], idle[3];
// While the main thread sleeps: what each core does then, by where (64 bytes of code at a time). core 3: it was awake
static struct { uint32_t at; uint16_t core, thread; uint32_t n; } during[1024];
static uint32_t asleep[3];
static KThread *main_game;
static void look_during(int core, const OSThread *t) {
    if (!main_game || !main_game->wait) return;
    os_add(&asleep[core], 1);
    uint32_t at = t ? t->context.srr0 & ~63u : 0;
    const char *name = t ? os_host_name(t) : "nothing";
    uint32_t thread = !strncmp(name, "game ", 5) ? (uint32_t)atoi(name + 5) : t ? 1000u + (uint8_t)name[0] : 0;
    uint32_t k = (at >> 6) * 2654435761u >> 22;                  // (each core has its own entries, so nobody else writes them)
    for (int i = 0; i < 64; i++, k = (k + 1) & 1023) {
        if (during[k].n && (during[k].at != at || during[k].core != core || during[k].thread != thread)) continue;
        during[k].at = at; during[k].core = (uint16_t)core; during[k].thread = (uint16_t)thread; during[k].n++;
        return;
    }
}

// ZLAU_STACKS=1: for each look at the main thread also who called whom. A record: picture << 8 | number of words that follow, the place, the
// return address in the register, then the return addresses on the stack from the inside out (each frame begins with where the one before it is)
enum { STACK_WORDS = 3 << 18, DEEP = 40 };
static uint32_t *stacks, n_stacks;
static void look_stack(const OSThread *t) {
    if (!stacks || n_stacks + DEEP + 3 > STACK_WORDS) return;
    uint32_t *r = stacks + n_stacks, n = 0, sp = t->context.gpr[1], end = (uint32_t)t->stackStart, low = (uint32_t)t->stackEnd;    // (stackStart is the upper end)
    r[++n] = t->context.srr0 | (timing_updates() == 2 ? 0x80000000u : 0);
    r[++n] = t->context.lr;
    if (sp >= low && sp + 8 <= end && !(sp & 3))
        for (uint32_t up = *(const uint32_t *)sp; n < DEEP + 2 && up > sp && up + 8 <= end && !(up & 3); sp = up, up = *(const uint32_t *)up) r[++n] = ((const uint32_t *)up)[1];
    r[0] = nvn_frame_count() << 8 | n;
    n_stacks += n + 1;
}
const uint32_t *stacks_get(uint32_t *words) { *words = n_stacks; return stacks; }

static int look(int core, void *arg) {
    (void)arg;
    while (!stop) {
        OSSleepTicks(OSMicrosecondsToTicks(997));                   // (not a divisor of anything the game does)
        total[core]++;
        OSThread *t = os_interrupted((uint32_t)core);
        look_during(core, t);
        if (!t) { idle[core]++; continue; }
        int k = 0;
        while (k < 63 && seen[core][k].n && seen[core][k].t != t) k++;
        seen[core][k].t = t; seen[core][k].n++;
        if (t == main_thread && n_pairs + 2 <= MAX) {
            pairs[n_pairs] = t->context.srr0 | (timing_updates() == 2 ? 0x80000000u : 0);
            pairs[n_pairs + 1] = t->context.lr;
            n_pairs += 2;
            look_stack(t);
        }
    }
    return 0;
}
// The console's own count of each thread's processor time, from samples_start to samples_stop (the samples can't tell two threads of the same
// priority apart when both want the same core)
static struct { OSThread *t; uint64_t ns, core[3], wakes; } spent[96];
static uint32_t n_spent, spent_frame;
static uint64_t spent_from;
static void spent_note(OSThread *t, const char *name) {
    (void)name;
    if (n_spent == 96) return;
    spent[n_spent].t = t; spent[n_spent].ns = t->coreTimeConsumedNs; spent[n_spent].wakes = t->wakeCount;
    for (int k = 0; k < 3; k++) spent[n_spent].core[k] = t->context.coretime[k];
    n_spent++;
}
static void spent_tell(OSThread *t, const char *name) {
    for (uint32_t k = 0; k < n_spent; k++) {
        if (spent[k].t != t) continue;
        uint64_t ns = t->coreTimeConsumedNs - spent[k].ns;
        if (ns > 1000000) printf("spent: %s: %llu us in %llu us, %llu wakes; by core %llu %llu %llu\n", name, (unsigned long long)ns / 1000, (unsigned long long)(os_now_ns() - spent_from) / 1000, (unsigned long long)(t->wakeCount - spent[k].wakes),
                                 (unsigned long long)(t->context.coretime[0] - spent[k].core[0]), (unsigned long long)(t->context.coretime[1] - spent[k].core[1]), (unsigned long long)(t->context.coretime[2] - spent[k].core[2]));
    }
}
void samples_start(void) {
    if (pairs || (getenv("ZLAU_SAMPLES") && !atoi(getenv("ZLAU_SAMPLES")))) return;
    if (!(pairs = malloc(MAX * 4))) return;
    if (getenv("ZLAU_STACKS")) stacks = malloc(STACK_WORDS * 4);
    main_thread = OSGetCurrentThread();
    main_game = kthread_current();
    spent_from = os_now_ns(); spent_frame = nvn_frame_count();
    os_each_thread(spent_note);
    static uint8_t stack[3][8192] __attribute__((aligned(16)));
    for (int core = 0; core < 3; core++) {
        OSCreateThread(&lookers[core], look, core, NULL, stack[core] + sizeof stack[core], sizeof stack[core], 0, (OSThreadAttributes)(1 << core));
        OSResumeThread(&lookers[core]);
    }
}
const uint32_t *samples_get(uint32_t *words) { *words = n_pairs; return pairs; }
void samples_stop(void) {
    if (!pairs) return;
    printf("spent: over %u pictures\n", (unsigned)(nvn_frame_count() - spent_frame));
    os_each_thread(spent_tell);
    stop = true;
    for (int core = 0; core < 3; core++) OSJoinThread(&lookers[core], NULL);
}
void samples_report(void) {
    for (int core = 0; core < 3 && pairs; core++) printf("asleep: core %d: looked %u times while the main thread slept\n", core, (unsigned)asleep[core]);
    for (int k = 0; k < 1024 && pairs; k++) if (during[k].n > 3) printf("asleep: core %u thread %u at %08x: %u\n", during[k].core, during[k].thread, (unsigned)during[k].at, (unsigned)during[k].n);
    for (int core = 0; core < 3 && pairs; core++) {
        printf("core %d: looked %u times, %u times nothing of the game was running\n", core, (unsigned)total[core], (unsigned)idle[core]);
        for (int k = 0; k < 64 && seen[core][k].n; k++) {
            OSThread *t = seen[core][k].t;
            printf("core %d: %u: %s%s\n", core, (unsigned)seen[core][k].n, os_host_name(t), t == main_thread ? " (THE GAME'S MAIN THREAD)" : "");
        }
    }
}
