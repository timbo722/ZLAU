// A test for waiting with a time limit (ZLAU_TEST_WAITS=seconds), in place of the game: on each core four threads wait for 40 to 440 us, and another core
// wakes them at just the moment their time is up. First with our own clock (os_wiiu.c), then with the system's OSWaitEventWithTimeout.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "main_wiiu.h"
#include "os.h"
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <stdio.h>
#include <malloc.h>
#include <stdlib.h>

enum { EACH = 4 };
static struct { OsWaiter *w; volatile uint32_t until, woken, late; } waits[3][EACH];
static uint32_t now(void) { return (uint32_t)OSGetSystemTime(); }
static uint32_t dice(uint32_t *s) { return *s = *s * 1664525u + 1013904223u, *s >> 12; }

static int waiter(int argc, const char **argv) {
    (void)argc;
    int core = (int)(intptr_t)argv / EACH, k = (int)(intptr_t)argv % EACH;
    uint32_t s = (uint32_t)(intptr_t)argv + 1;
    for (;;) {
        uint32_t ns = 40000 + dice(&s) % 400000;
        waits[core][k].until = (now() + ns / 16) | 1;                // (62 ticks are a microsecond: nearly the same)
        if (os_wait(waits[core][k].w, ns)) waits[core][k].late++; else waits[core][k].woken++;
    }
    return 0;
}
static int waker(int argc, const char **argv) {                      // (never rests: nothing else is to run on the cores)
    (void)argc;
    int core = (int)(intptr_t)argv;
    uint32_t s = 77;
    for (;;) for (int k = 0; k < EACH; k++) {
        uint32_t u = waits[core][k].until;
        if (!u || (int32_t)(now() + dice(&s) % 512 - u) < 0) continue;     // up to 8 us before it
        waits[core][k].until = 0;
        os_wake(waits[core][k].w);
    }
    return 0;
}
static int teller(int argc, const char **argv) {
    (void)argc;
    int seconds = (int)(intptr_t)argv;
    for (int t = 0; t < 2 * seconds; t++) {
        if (t == seconds) os_own_clock(false);
        OSSleepTicks(OSSecondsToTicks(1));
        uint32_t n[3][2] = { 0 };
        for (int c = 0; c < 3; c++) for (int k = 0; k < EACH; k++) { n[c][0] += waits[c][k].woken; n[c][1] += waits[c][k].late; }
        printf("waits: %s, %d s; woken and too late, core 0: %u %u, core 1: %u %u, core 2: %u %u\n", t < seconds ? "our clock" : "the system's", t % seconds + 1,
               (unsigned)n[0][0], (unsigned)n[0][1], (unsigned)n[1][0], (unsigned)n[1][1], (unsigned)n[2][0], (unsigned)n[2][1]);
    }
    printf("waits: all done, nothing froze\n");
    wiiu_ended(0);
    return 0;
}
static void go(int (*f)(int, const char **), int arg, int prio, int core) {
    OSThread *t = memalign(16, sizeof *t);
    uint8_t *stack = memalign(16, 16384);
    if (!t || !stack || !OSCreateThread(t, (OSThreadEntryPointFn)f, 0, (char *)(intptr_t)arg, stack + 16384, 16384, prio, (OSThreadAttributes)(1 << core))) { printf("waits: no thread\n"); return; }
    OSSetThreadName(t, "waits");
    OSResumeThread(t);
}
bool waits_test(void) {
    int seconds = getenv("ZLAU_TEST_WAITS") ? atoi(getenv("ZLAU_TEST_WAITS")) : 0;
    if (seconds <= 0) return false;
    os_own_clock(true);
    for (int c = 0; c < 3; c++) for (int k = 0; k < EACH; k++) waits[c][k].w = os_waiter_new();
    for (int c = 0; c < 3; c++) { for (int k = 0; k < EACH; k++) go(waiter, c * EACH + k, 10, c); go(waker, c, 20, (c + 1) % 3); }
    go(teller, seconds, 5, 2);
    return true;
}
