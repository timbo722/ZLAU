// What the game asks to hear, and what becomes of it (ZLAU_HEARD=1; the voices themselves: services/audio.c).
//   heard: start ...   the game starts a sound; the answer of its sound library: 0 started, 1 others were more important, 2 and 3 no such sound,
//                      others: it can't be played now (its data isn't there yet, or there is no room for it; 4 the same sound has just been started; 17 its source is switched off)
//   heard: read ...    a piece of a sound file took longer than 20 ms to come
//   heard: voice ...   a voice of the mixer has ended, and how much of its sound was played
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "heard.h"
#include "guest_memory.h"
#include "hle.h"
#include "os.h"
#include "nvn/nvn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Game 1.0.1: the ways a sound is started, by the player itself or by something that makes sounds (the last two: with a place in the world). All: (who, handle, sound's number, ...)
static const uint32_t starts[] = { 0x90e7d60, 0x90e61c0, 0x90e6210, 0x90e6250, 0x90e4c30, 0x90e4c60 };
enum { STARTS = sizeof starts / sizeof *starts };
static RecompFunc game_start[STARTS];
bool heard_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("ZLAU_HEARD") && atoi(getenv("ZLAU_HEARD"));
    return on;
}
static void start(CPU *c, int way) {
    uint32_t id = (uint32_t)c->x[2];
    uint64_t from = os_now_ns();
    game_start[way](c);
    printf("heard: start [%u] %u ms: %08x -> %u (%u us, way %d)\n", (unsigned)nvn_frame_count(), (unsigned)(from / 1000000), (unsigned)id, (unsigned)c->x[0], (unsigned)((os_now_ns() - from) / 1000), way);
}
static void start0(CPU *c) { start(c, 0); }
static void start1(CPU *c) { start(c, 1); }
static void start2(CPU *c) { start(c, 2); }
static void start3(CPU *c) { start(c, 3); }
static void start4(CPU *c) { start(c, 4); }
static void start5(CPU *c) { start(c, 5); }
void heard_read(const char *path, uint64_t at, uint64_t size, uint64_t began_ns) {
    uint32_t us = (uint32_t)((os_now_ns() - began_ns) / 1000);
    const char *name = strrchr(path, '/');
    if (us > 20000) printf("heard: read [%u] %u ms: %u bytes at %u of %s took %u us\n", (unsigned)nvn_frame_count(), (unsigned)(began_ns / 1000000), (unsigned)size, (unsigned)at, name ? name + 1 : path, (unsigned)us);
}
void heard_init(void) {
    if (!heard_on()) return;
    static const HleFunc ours[STARTS] = { start0, start1, start2, start3, start4, start5 };
    for (int k = 0; k < STARTS; k++) {
        game_start[k] = recomp_lookup(starts[k]);
        if (!game_start[k] || hle_replace(starts[k], ours[k])) printf("heard: not the function that was expected (%d)\n", k);
    }
}
