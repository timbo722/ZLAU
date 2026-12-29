// How many steps the game makes for each picture, beside the time that really passed.
//
// The game counts the refreshes of the screen (60 a second). When a picture is done it looks how many it missed, and makes that many extra steps before the next
// picture, with a least and a most number. But if the picture was cheap to make (less than 13.3 ms of the main thread and 14.2 ms of the graphics chip) it takes one
// refresh for an accident and forgets it: that picture's steps are lost. It also asks for the next picture to stay on the screen as many refreshes as it made steps.
//
// Where a picture takes 35 to 55 ms that made Link run at 40% of his speed in one picture and at 90% in the next, or make two steps in a picture that was shown for one
// refresh only. So here the steps follow the real time (ZLAU_EVEN=0: the game's own way; 2: never more than two steps):
// - no refresh is forgotten: when the game has fallen a whole step behind the clock, the next picture gets one step more (at most three, the game's own most is two);
// - a picture isn't shown sooner than its own steps take, and time lost earlier isn't made up by showing pictures faster;
// - where one refresh isn't enough for a picture again and again, every picture gets two steps and two refreshes, until one seems enough;
// - when the game waits for the next refresh and its picture was late already, it gets the refresh at once, not up to 16 ms later.
// After a long stop (loading) nothing is made up. At 60 pictures with one step and at 30 with two nothing is different from the game's own way.
//
// ZLAU_PACE=1: every 120 pictures the speed of the game in numbers; ZLAU_PACE=first,last: and each of these pictures.
// ZLAU_TEST_SLOW=from,to,first: 120 pictures from there on take from..to ms at least, by a fixed list of random numbers; the next 120 the same, but every second stretch
// of 20 as fast as they come; after that all of them as fast as they come.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "pace.h"
#include "guest_memory.h"
#include "hle.h"
#include "os.h"
#include "kernel.h"
#include "timing.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { DECIDE = 0x8010910, TICK = 0x9435570 };                  // game 1.0.1
#define FRAMEWORK 0x9cccb30u
enum { REFRESHES = 0x81ac, CHIP_NS = 0x81c0,                    // of the graphics object
       BEGAN = 0x40, WAITED = 0x48, SEEN = 0x4dc, LEFT = 0x4e0, NOW = 0x4e1, LEAST = 0x4e2, MOST = 0x4e3 };       // of the main loop's object
static RecompFunc game_decide;
static int on, first, last, even;
static uint32_t steps = 1;                                      // in the picture now being made
static struct { uint32_t missed, cpu_us, chip_us; uint8_t least, most, extra; } made;

static uint32_t choose(uint32_t least, uint32_t most);
static void decide(CPU *c) {                                    // (the picture is handed over in here)
    uint64_t loop = g_ld64(c->x[0] + 8), p = g_ld64(FRAMEWORK), chip = p ? g_ld64(p + 8) : 0;
    uint32_t seen = g_ld32(loop + SEEN), count = chip ? g_ld32(chip + REFRESHES) : 0;
    uint64_t took = (hle_call(c, TICK, 0, 0, 0, 0) - g_ld64(loop + BEGAN)) * 625 / 12, waited = g_ld64(loop + WAITED);
    game_decide(c);
    made.missed = count - seen;
    made.cpu_us = (uint32_t)((took - waited) / 1000);
    made.chip_us = chip ? (uint32_t)(g_ld64(chip + CHIP_NS) / 1000) : 0;
    if (even) {
        uint32_t s = choose(g_ld8(loop + LEAST), g_ld8(loop + MOST));
        g_st8(loop + NOW, (uint8_t)(s - 1));
        g_st8(loop + LEFT, (uint8_t)(s - 1));
    }
    made.least = g_ld8(loop + LEAST); made.most = g_ld8(loop + MOST); made.extra = g_ld8(loop + NOW);
    steps = 1u + made.extra;
}

#define REFRESH 16666667ll
static volatile int owed;                                       // a refresh the game may have at once
static int base = 1;                                            // 2: two steps and two refreshes for every picture
static uint32_t hold = 1;                                       // the picture now being made stays away for so many refreshes at least
static int64_t behind;                                          // of the game's time behind the clock, in ns

// Before the picture is shown: its time. Returns false if that is not for us to say.
bool pace_wait(void) {
    static int64_t shown;
    static uint32_t late, fits, need = 60, since;               // late: the last 16 pictures, one bit each
    if (!even) return false;
    int64_t now = (int64_t)os_now_ns(), due = shown + (int64_t)hold * REFRESH, took = now - shown;
    if (now < due) { os_sleep_until((uint64_t)due); now = due; }
    else if (now < due + 2000000) now = due;                    // (a little late: the next one is measured from where this one should have been)
    int64_t real = now - shown, made_ = (int64_t)steps * REFRESH;
    shown = now;
    if (real > 100000000) { behind = 0; late = 0; }             // a stop
    else {
        behind += real - made_;
        if (behind < 0) behind = 0;
        if (behind > 2 * REFRESH) behind = 2 * REFRESH;
        since++;
        if (base == 1) {
            late = late << 1 | (real > REFRESH * 5 / 4);
            if (__builtin_popcount(late & 0xffff) >= 4) {
                base = 2; late = 0; fits = 0;
                need = since < 300 ? (need < 1800 ? need * 2 : need) : 60;     // (tried too soon: wait longer the next time)
            }
        } else {
            fits = took < REFRESH * 3 / 2 && steps <= 2 ? fits + 1 : 0;
            if (fits >= need) { base = 1; since = 0; late = 0; }
        }
    }
    owed = 1;
    return true;
}
// How many steps the next picture makes
static uint32_t choose(uint32_t least, uint32_t most) {
    uint32_t s = most ? (uint32_t)base : 1, limit = even == 2 ? 2 : 3;
    hold = s;
    if (most && behind >= REFRESH - 1000000 && s < limit) s++;
    if (s < 1 + least) s = hold = 1 + least;
    return s;
}
// The main thread is about to sleep on addr. Is that its wait for the next refresh? (It forgets earlier refreshes just before, so this one can't come sooner.)
void pace_main_waits(uint64_t addr) {
    if (!owed) return;
    uint32_t p = (uint32_t)g_ld64(FRAMEWORK), object = p ? (uint32_t)g_ld64(p + 8) : 0;
    if (!object || addr - (object + 0x81a0) >= 0x40) return;
    owed = 0;
    vi_vsync_now(false);
}

#define N 120
static int by_size(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }
void pace_present(uint32_t frame) {
    static uint64_t before;
    static uint32_t speed[N], n, hist[8], ms, slow, fast, jump;
    static uint32_t was, ten_us[10], ten_steps[10], tens, least_ten = ~0u, most_ten;       // (ten pictures together: what an eye would call "he runs fast now")
    if (!on) return;
    uint64_t now = os_now_ns();
    uint32_t us = (uint32_t)((now - before) / 1000);
    if (before && us) {
        uint32_t s = steps * 16666667ull / 10 / us;             // in percent of the game's own speed
        if ((int)frame >= first && (int)frame <= last)
            printf("pace: [%u] %u us, %u steps, speed %u; then missed %u, main thread %u us, chip %u us, extra %u (%u to %u)\n", (unsigned)frame, (unsigned)us, (unsigned)steps, (unsigned)s, (unsigned)made.missed,
                   (unsigned)made.cpu_us, (unsigned)made.chip_us, made.extra, made.least, made.most);
        ten_us[tens % 10] = us; ten_steps[tens++ % 10] = steps;
        uint32_t u10 = 0, s10 = 0;
        for (int k = 0; k < 10; k++) { u10 += ten_us[k]; s10 += ten_steps[k]; }
        uint32_t t10 = (uint32_t)(s10 * 1666667ull / u10);
        if (n >= 10) { if (t10 < least_ten) least_ten = t10; if (t10 > most_ten) most_ten = t10; }
        speed[n++] = s;
        hist[steps < 7 ? steps : 7]++;
        ms += us;
        slow += s < 80; fast += s > 120;
        jump += was && (s * 10 > was * 13 || was * 10 > s * 13);
        was = s;
        if (n == N) {
            uint32_t all = 0;
            for (int k = 1; k < 8; k++) all += hist[k] * (uint32_t)k;
            qsort(speed, N, sizeof *speed, by_size);
            printf("pace: to picture %u: %u.%u ms a picture, steps 1/2/3/4+: %u/%u/%u/%u, game speed %u%%; single pictures: slowest twentieth %u%%, middle %u%%, fastest twentieth %u%%; under 80%%: %u, over 120%%: %u, changes of a third or more: %u; ten together: %u%% to %u%%\n",
                   (unsigned)frame, (unsigned)(ms / N / 1000), (unsigned)(ms / N % 1000 / 100), (unsigned)hist[1], (unsigned)hist[2], (unsigned)hist[3], (unsigned)(hist[4] + hist[5] + hist[6] + hist[7]),
                   (unsigned)(all * 1666667ull / (ms ? ms : 1)), (unsigned)speed[N / 20], (unsigned)speed[N / 2], (unsigned)speed[N - N / 20], (unsigned)slow, (unsigned)fast, (unsigned)jump, (unsigned)least_ten, (unsigned)most_ten);
            least_ten = ~0u; most_ten = 0;
            memset(hist, 0, sizeof hist);
            n = ms = slow = fast = jump = 0;
        }
    }
    before = os_now_ns();
}

void pace_test(void) {
    static int from = -1, to, start;
    static uint64_t before;
    static uint32_t dice = 12345, n;
    if (from < 0) { from = 0; const char *s = getenv("ZLAU_TEST_SLOW"); if (s) sscanf(s, "%d,%d,%d", &from, &to, &start); }
    if (from <= 0) return;
    n++;
    int at = (int)n - start;
    dice = dice * 1103515245u + 12345u;
    int ms = from + (int)((dice >> 16) % (unsigned)(to - from + 1));
    if (before && at >= 0 && (at < 120 || (at < 240 && at / 20 % 2))) os_sleep_until(before + (uint64_t)ms * 1000000);
    before = os_now_ns();
}

void pace_init(void) {
    const char *s = getenv("ZLAU_PACE");
    even = getenv("ZLAU_EVEN") ? atoi(getenv("ZLAU_EVEN")) : 1;
    if (timing_on()) even = 0;                                  // (the speed tests have a clock of their own)
    bool log = s && atoi(s) > 0;
    if (!log && !even) return;
    if (!log || sscanf(s, "%d,%d", &first, &last) < 2) first = last = 0;
    game_decide = recomp_lookup(DECIDE);
    // is it this function in this version of the game?
    if (!game_decide || hle_replace(DECIDE, decide)) { printf("pace: not the function that was expected\n"); even = 0; return; }
    on = log;
}
