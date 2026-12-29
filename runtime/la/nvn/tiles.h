// See tiles.c.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
#include <stdint.h>
uint32_t tile_place(uint32_t x, uint32_t y, uint32_t bytes);    // which place in its tile, 0 to 63
uint32_t tile_row(uint32_t bytes);
void tile_all(uint8_t *to, uint32_t pitch, const uint8_t *from, uint32_t row, uint32_t width, uint32_t height, uint32_t bytes);
