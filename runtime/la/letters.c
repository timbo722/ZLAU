// New letters. The game keeps every letter it has used so far in one sheet (1024x2048, a byte for each pixel) and draws a new one into it with the processor, when a
// text needs it. It tells nobody: on the Switch the graphics chip reads the same memory. Here the chip has a copy, and looking through 2 MiB for changes takes
// about 7 ms on the Wii U, so it was done for every 30th picture only, and a new letter was missing for up to 30 pictures ("tems" for "Items").
// So the two functions that write into the sheet say so when they are done.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "letters.h"
#include "guest_memory.h"
#include "hle.h"
#include <stdio.h>
#include <stdlib.h>

enum { ADD = 0x9125320, CLEAR = 0x9125f00 };            // game 1.0.1. The font (x0): +0x20 the sheet, +0x50 the list of letters that wait to be drawn
extern void gpu_letters_written(uint32_t sheet);
static RecompFunc game_add, game_clear;

static void add(CPU *c) {
    uint64_t font = c->x[0];
    bool some = g_ld64(font + 0x58) != font + 0x50;
    game_add(c);
    if (some) gpu_letters_written(g_ld32(font + 0x20));
}
static void clear(CPU *c) {
    uint64_t font = c->x[0];
    game_clear(c);
    gpu_letters_written(g_ld32(font + 0x20));
}
void letters_init(void) {
    const char *on = getenv("ZLAU_LETTERS");            // 0: as before
    if (on && *on == '0') return;
    game_add = recomp_lookup(ADD); game_clear = recomp_lookup(CLEAR);
    // are these the functions that are meant?
    if (!game_add || !game_clear || !hle_is(ADD, 0x2C, 0x5512585f) || !hle_is(CLEAR, 0x14, 0xa1ce8450)) {
        printf("letters: not the functions that were expected, left to the game\n");
        return;
    }
    hle_replace(ADD, add);
    hle_replace(CLEAR, clear);
}
