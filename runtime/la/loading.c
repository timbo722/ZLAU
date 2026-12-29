// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "loading.h"
#include "os.h"
#include <stdio.h>
#include <string.h>

// Where each step begins, in percent: how long the steps took on a real Wii U (7.9, 0.1, 0.2 and 9.6 seconds). Inside a step it goes by what is really done.
static const struct { int from; const char *text; } steps[] = {
    [LOAD_BEGIN] = { 0, "Getting ready" }, [LOAD_PROGRAM] = { 1, "Reading the game's program" }, [LOAD_LIST] = { 45, "Listing the game's files" },
    [LOAD_LINKS] = { 46, "Connecting the program's parts" }, [LOAD_GAME] = { 47, "Starting the game" }, [LOAD_DONE] = { 100, "Ready" },
};
static volatile int now;
static volatile uint32_t part;                          // of this step, in thousandths
static const char *volatile name;

void loading_step(int step, uint32_t done, uint32_t of, const char *what) {
    if (now == LOAD_DONE || step < now) return;
    if (step != now) {
        static uint64_t start;
        uint64_t t = os_now_ns();
        if (!start) start = t;
        printf("loading: %s, after %u ms\n", steps[step].text, (unsigned)((t - start) / 1000000));
        part = 0;
        name = NULL;
        now = step;
    }
    if (what) name = what;
    uint32_t p = !of ? 0 : done >= of ? 1000 : (uint32_t)((uint64_t)done * 1000 / of);
    if (p > part) part = p;
}

int loading_percent(void) {
    int s = now;
    if (s == LOAD_DONE) return 100;
    int p = steps[s].from + (steps[s + 1].from - steps[s].from) * (int)part / 1000;
    return p > 99 ? 99 : p;
}

void loading_text(char *to, uint32_t size) {
    const char *n = name, *last = n ? strrchr(n, '/') : NULL;
    snprintf(to, size, n ? "%s: %s" : "%s", steps[now].text, last ? last + 1 : n);
}
