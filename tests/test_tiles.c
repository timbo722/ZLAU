// tile_all against tile_place, one pixel at a time, for every size of pixel. Run: tests/tiles.sh
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "../runtime/la/nvn/tiles.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(void) {
    int bad = 0;
    for (uint32_t bytes = 1; bytes <= 16; bytes *= 2) {
        uint8_t seen[64] = { 0 };
        for (uint32_t y = 0; y < 8; y++) for (uint32_t x = 0; x < 8; x++) seen[tile_place(x, y, bytes)]++;
        for (int i = 0; i < 64; i++) if (seen[i] != 1) bad++;
        uint32_t w = 40, h = 24, across = tile_row(bytes), pitch = (w + across - 1) / across * across, row = w * bytes;
        uint8_t *a = malloc(row * h), *b = calloc(pitch * h, bytes), *c = calloc(pitch * h, bytes);
        for (uint32_t i = 0; i < row * h; i++) a[i] = (uint8_t)(i * 2654435761u >> 24);
        tile_all(b, pitch * bytes, a, row, w, h, bytes);
        for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++)
            memcpy(c + (y / 8 * 8 * pitch + x / 8 * 64 + tile_place(x, y, bytes)) * bytes, a + y * row + x * bytes, bytes);
        if (memcmp(b, c, pitch * h * bytes)) { printf("%u bytes: different\n", bytes); bad++; }
        free(a); free(b); free(c);
    }
    printf(bad ? "tiles: %d WRONG\n" : "tiles: all right\n", bad);
    return bad != 0;
}
