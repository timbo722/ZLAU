// The end of a frame: counted, and paced as the screen would.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "commands.h"
#include "../hand.h"
#include "../timing.h"
#include "../loading.h"
#include "../pace.h"
#include <stdio.h>
#include <stdlib.h>

static volatile uint32_t frames;
uint64_t nvn_frame_count(void) { return frames; }

// ZLAU_TEST_PACE=ms,ms,ms: as slow as a console, in Cemu: that much longer for every frame, every picture of a movie, and every one shown
void test_slow(int what) {
    static int ms[3] = { -1 };
    if (ms[0] < 0) { const char *s = getenv("ZLAU_TEST_PACE"); ms[0] = 0; if (s) sscanf(s, "%d,%d,%d", &ms[0], &ms[1], &ms[2]); }
    if (ms[what] > 0) os_sleep_ns(ms[what] * 1000000ll);
}

void nvn_present(const Window *w, uint64_t texture) {
    if (!frames) loading_step(LOAD_DONE, 0, 0, NULL);
    test_slow(0);
    pace_test();
    static uint64_t next, mark, busy;                          // busy: time the game spent, without the wait here
    static uint32_t late, misses;
    extern uint32_t dispatch_misses;
    uint64_t now = os_now_ns(), step = 16666667ull * (w->present_interval ? w->present_interval : 1);
    if (!mark) { mark = now; next = now; }
    if (now > next + 100000000) next = now;                    // far behind: start again from here
    if (now > next) late++;
    uint64_t t0 = now;
    if (nvn_drawing) gpu_present(w, (uint32_t)texture);
    now = os_now_ns();
    if (!timing_on() && !pace_wait() && now < next) os_sleep_until(next);
    now = os_now_ns();
    busy += now - t0;
    next += step;
    if (++frames == 1) fprintf(stderr, "nvn: frame 1 presented\n");
    if (frames % 300 == 0) {
        hand_report();
        fprintf(stderr, "nvn: frame %u: %u ms apart, %u ms of it waiting for the screen, %u of 300 late, %u calls per frame looked up the slow way\n", (unsigned)frames,
                (unsigned)((now - mark) / 300000000), (unsigned)(busy / 300000000), (unsigned)late, (unsigned)((dispatch_misses - misses) / 300));
        misses = dispatch_misses;
        mark = now; busy = 0; late = 0;
    }
    if (timing_on()) timing_present(frames);
    pace_present(frames);
}
