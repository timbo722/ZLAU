// The order the Wii U's GPU wants the pixels (or compressed blocks) of a texture in: small tiles of 8 x 8, one after the other. Compressed
// textures have to be like that: Cemu also takes them in rows, the console's graphics chip isn't made for it.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "tiles.h"
#include <string.h>

// Which bits of x (0 to 2) and y (4 to 6) make up the place in the tile, lowest first, for 1, 2, 4, 8 and 16 bytes each
static const uint8_t order[5][6] = { { 0, 1, 2, 5, 4, 6 }, { 0, 1, 2, 4, 5, 6 }, { 0, 1, 4, 2, 5, 6 }, { 0, 4, 1, 2, 5, 6 }, { 4, 0, 1, 2, 5, 6 } };
static int kind_of(uint32_t bytes) { return bytes == 1 ? 0 : bytes == 2 ? 1 : bytes == 4 ? 2 : bytes == 8 ? 3 : 4; }

uint32_t tile_place(uint32_t x, uint32_t y, uint32_t bytes) {
    const uint8_t *o = order[kind_of(bytes)];
    uint32_t at = 0;
    for (int i = 0; i < 6; i++) at |= ((o[i] & 4 ? y : x) >> (o[i] & 3) & 1) << i;
    return at;
}
uint32_t tile_row(uint32_t bytes) { return bytes < 4 ? 32 / bytes : 8; }        // rows are that many long, or a multiple

// width, height: a multiple of 8; row: from one row to the next in `from`, pitch: in `to`, both in bytes
void tile_all(uint8_t *to, uint32_t pitch, const uint8_t *from, uint32_t row, uint32_t width, uint32_t height, uint32_t bytes) {
    // all but the smallest kind come in runs of 16 bytes that lie together in both orders
    uint32_t run = bytes == 1 ? 8 : 16, across = 8 * bytes / run, place[8][8];
    for (uint32_t y = 0; y < 8; y++) for (uint32_t i = 0; i < across; i++) place[y][i] = tile_place(i * run / bytes, y, bytes) * bytes;
    for (uint32_t ty = 0; ty < height; ty += 8, to += pitch * 8, from += row * 8) {
        uint8_t *t = to;
        for (uint32_t tx = 0; tx < width; tx += 8, t += 64 * bytes)
            for (uint32_t y = 0; y < 8; y++) {
                const uint8_t *f = from + y * row + tx * bytes;
                const uint32_t *p = place[y];
                if (bytes == 1) memcpy(t + p[0], f, 8);
                else for (uint32_t i = 0; i < across; i++) memcpy(t + p[i], f + i * 16, 16);
            }
    }
}
