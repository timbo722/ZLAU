// See timing.h. How it works: the game runs one update for each screen refresh it sees, then draws once. So refreshes are
// made here, 1 or 2 per frame in turns, however long a frame really takes: the same work on any machine.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "timing.h"
#include "guest_memory.h"
#include "kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __WIIU__
#include "main_wiiu.h"
#include <coreinit/core.h>
#endif

// The game skips a missed refresh if the frame was cheap (found by ZLAA): with these two limits at 0 it never does. Game 1.0.1.
#define LIMIT_CPU 0x9caf1f8u
#define LIMIT_GPU 0x9caf1e8u
#define FRAMEWORK 0x9cccb30u                                    // leads to the object that holds the refresh event

bool timing_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("ZLAU_TIMING") && atoi(getenv("ZLAU_TIMING"));
    return on;
}
volatile uint8_t timing_off;
static int ab_count(void) {
    const char *s = getenv("ZLAU_AB");
    int n = s && *s ? 1 : 0;
    for (; s && *s; s++) n += *s == ',';
    return n;
}
int timing_ab(const char *name) {
    int k = 1;
    for (const char *s = getenv("ZLAU_AB"); s && *s; k++) {
        size_t n = strcspn(s, ",");
        if (n == strlen(name) && !memcmp(s, name, n)) return k;
        s += n + (s[n] == ',');
    }
    return 0;
}
static FrameTime times[TIMING_MAX];
static volatile uint32_t n_times;
static int updates = 1;
static volatile uint64_t last_present;
static volatile uint64_t last_open;
void timing_file_opened(void) { if (timing_on()) last_open = os_now_ns(); }
static volatile uint32_t big_reads;
void timing_big_read(int change) { os_add(&big_reads, change); timing_file_opened(); }
int timing_updates(void) { return updates; }

// ZLAU_WAITS=1: what the main thread waits for
static struct { const char *what; uint32_t where, n[2]; uint64_t ns[2]; } waits[48];
static uint32_t n_waits, waited_frames[2];
static KThread *main_one;

// ZLAU_TIMELINE: see timing.h
volatile bool timeline_on;
static ThreadNote *notes;
static uint32_t n_notes;
void timeline_note(int kind, uint32_t thread, uint32_t where) {
    uint32_t k = __atomic_fetch_add(&n_notes, 1, __ATOMIC_RELAXED);
    if (k >= TIMELINE_MAX) { timeline_on = false; return; }
    int core = 0;
#ifdef __WIIU__
    core = (int)OSGetCoreId();
#endif
    notes[k] = (ThreadNote){ (uint32_t)(os_now_ns() / 1000), where, (uint16_t)thread, (uint8_t)kind, (uint8_t)core };
}
const ThreadNote *timeline_get(uint32_t *n) {
    timeline_on = false;
    *n = !notes ? 0 : n_notes < TIMELINE_MAX ? n_notes : TIMELINE_MAX;
    return notes;
}
static void timeline_frame(uint32_t frame, uint32_t id) {
    static int at = -1;
    if (at < 0) at = getenv("ZLAU_TIMELINE") ? atoi(getenv("ZLAU_TIMELINE")) : 0;
    if (!at) return;
    if ((int)frame == at && !notes && (notes = calloc(TIMELINE_MAX, sizeof *notes))) timeline_on = true;
    if (timeline_on) timeline_note(NOTE_PICTURE, id, frame * 4 + (uint32_t)updates);
}
void timing_waited(const char *what, uint32_t where, uint64_t from) {
    if (!main_one || kthread_current() != main_one) return;
    uint32_t k = 0, u = updates == 2;
    while (k < n_waits && (waits[k].what != what || waits[k].where != where)) k++;
    if (k == 48) return;
    if (k == n_waits) { waits[k].what = what; waits[k].where = where; n_waits++; }
    waits[k].n[u]++;
    waits[k].ns[u] += os_now_ns() - from;
}
static void waits_frame(uint32_t frame, KThread *t) {
    static int on = -1;
    if (on < 0) on = getenv("ZLAU_WAITS") && atoi(getenv("ZLAU_WAITS"));
    if (!on) return;
    main_one = t;
    waited_frames[updates == 2]++;
    if (frame % 120) return;
    for (uint32_t k = 0; k < n_waits; k++)
        printf("waits: to %u: %-22s %08x: one update %5u us a frame, %4u times in %u frames; two updates %5u us, %4u times in %u\n", (unsigned)frame, waits[k].what, (unsigned)waits[k].where,
               (unsigned)(waited_frames[0] ? waits[k].ns[0] / 1000 / waited_frames[0] : 0), (unsigned)waits[k].n[0], (unsigned)waited_frames[0],
               (unsigned)(waited_frames[1] ? waits[k].ns[1] / 1000 / waited_frames[1] : 0), (unsigned)waits[k].n[1], (unsigned)waited_frames[1]);
    memset(waits, 0, sizeof waits);
    n_waits = waited_frames[0] = waited_frames[1] = 0;
}
const FrameTime *timing_get(uint32_t *n) { *n = n_times; return times; }

static int by_size(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }
void timing_summary(char *text, unsigned size) {                // (only for one caller at a time)
    static uint32_t v[2][TIMING_FRAMES];
    uint32_t n[2] = { 0, 0 }, all = n_times;
    text[0] = 0;
    for (uint32_t k = 0; k < all; k++) {
        const FrameTime *f = &times[k];
        uint32_t at = f->frame - 1 - 2100, u = f->updates == 2;
        if (at < TIMING_FRAMES && at % 120 >= 4 && !f->off) v[u][n[u]++] = f->busy_us;
    }
    if (n[0] < 20 || n[1] < 20) return;
    for (int u = 0; u < 2; u++) qsort(v[u], n[u], sizeof v[u][0], by_size);
    int one = (int)v[0][n[0] / 2], two = (int)v[1][n[1] / 2];
    snprintf(text, size, "2 updates and a draw: %d.%d ms (update %d.%d, draw %d.%d; 95%% under %d; %u frames)", two / 1000, two % 1000 / 100,
             (two - one) / 1000, abs(two - one) % 1000 / 100, (2 * one - two) / 1000, abs(2 * one - two) % 1000 / 100,
             (int)v[1][n[1] * 95 / 100] / 1000, (unsigned)(n[0] + n[1]));
}

bool timing_vsync_quiet(uint64_t now) {                       // (movies and loading wait for refreshes without presenting)
    uint64_t last = last_present;
    return timing_on() && last && now < last + 1000000000;
}

// The main thread is about to sleep on addr. If that is its wait for the next refresh: here it is.
// (It forgets earlier refreshes just before that wait, so this one can't come sooner.)
void timing_main_waits(uint64_t addr) {
    if (!last_present) return;
    uint32_t p = (uint32_t)g_ld64(FRAMEWORK), object = p ? (uint32_t)g_ld64(p + 8) : 0;
    if (object && addr - (object + 0x81a0) < 0x40) vi_vsync_now(false);
}

void timing_present(uint32_t frame) {
    static uint64_t from, waited_from;
    static int first = -1, block;
    KThread *t = kthread_current();
    uint64_t now = os_now_ns(), waited = t->waited_ns;
    if (first < 0) {
        first = getenv("ZLAU_TIMING_FROM") ? atoi(getenv("ZLAU_TIMING_FROM")) : 2100;
        block = getenv("ZLAU_TIMING_BLOCK") ? atoi(getenv("ZLAU_TIMING_BLOCK")) : 120;
    }
#ifdef __WIIU__
    static int samples_at;                               // ZLAU_SAMPLES_AT=picture: where the main thread is, noted from then on
    if (!samples_at) samples_at = getenv("ZLAU_SAMPLES_AT") ? atoi(getenv("ZLAU_SAMPLES_AT")) : first + TIMING_FRAMES + 30;
    if ((int)frame == samples_at) samples_start();         // (after the timed frames, so it can't change them)
#endif
    static uint64_t ended;                                   // (when the frame before this one ended: from there to `from` is the rest)
    waits_frame(frame, t);
    timeline_frame(frame, (uint32_t)t->id);
    if (from && n_times < TIMING_MAX) {
        FrameTime *f = &times[n_times];
        *f = (FrameTime){ .frame = frame, .updates = (uint8_t)updates, .off = timing_off, .rest_us10 = (uint16_t)(from > ended && from - ended < 600000000 ? (from - ended) / 10000 : 0), .wall_us = (uint32_t)((now - from) / 1000),
                          .waited_us = (uint32_t)((waited - waited_from) / 1000) };
        f->busy_us = f->wall_us > f->waited_us ? f->wall_us - f->waited_us : 0;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        n_times++;
    }
    ended = now;
    static uint64_t next;                                    // never faster than the real game, or it outruns its loading
    next = now > next + 100000000 ? now : next + 16666667ull * (unsigned)updates;
    os_sleep_until(next);
    timing_waited("the screen clock", 0, now);
    // Buttons are pressed at fixed frames. While files are being opened, frames before the timed ones come slowly, so that a
    // slow SD card has loaded what the next press needs.
    static uint32_t held_ms;
    if ((int)frame < first) for (int k = 0; k < 10 && (os_now_ns() < last_open + 1500000000 || big_reads); k++) { os_sleep_ns(20000000); held_ms += 20; }
    if ((int)frame == first && getenv("ZLAU_AB")) printf("timing: switched off in turns: %s\n", getenv("ZLAU_AB"));
    if ((int)frame == first) printf("timing: %d frames\n", TIMING_FRAMES);
    if ((int)frame == first) printf("timing: starts at frame %u; loading held frames back by %u ms\n", (unsigned)frame, (unsigned)held_ms);
    now = os_now_ns();
    g_st64(LIMIT_CPU, 0);
    g_st64(LIMIT_GPU, 0);
    updates = (int)frame < first ? 1 : 1 + (int)(((frame - (uint32_t)first) / (uint32_t)block) & 1);
    static int n_ab = -1;
    if (n_ab < 0) n_ab = ab_count();
    uint32_t at = frame - (uint32_t)first, part = at / TIMING_STRETCH;
    timing_off = n_ab && (int)frame >= first && at < TIMING_FRAMES && (part & 1) ? (uint8_t)(1 + (part / 2 + at / (2 * (uint32_t)block)) % (uint32_t)n_ab) : 0;
    uint64_t was = os_now_ns();
    kthread_cores();
    timing_waited("cores", 0, was);
#ifdef __WIIU__
    static int lines = -1;
    if (lines < 0) lines = copy_lines;
    copy_lines = lines && !AB_OFF("lines");
#endif
    last_present = now;
    was = os_now_ns();
    for (int k = 1; k < updates; k++) vi_vsync_now(true);          // (the last one comes when the game waits for it: below)
    if (updates > 1) timing_waited("refresh counted", 0, was);
    waited_from = t->waited_ns;
    from = os_now_ns();
}
