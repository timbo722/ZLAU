/* Which lamps shine on which part of the screen. The game has a small program for the graphics chip that works this out before it draws the
 * light (compute shader b16e97427f226219); this does the same on the processor. The screen is cut into square tiles; each gets a list of the
 * numbers of up to 16 lamps, and how many there are.
 * Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE. */
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

enum { LAMPS = 32, LAMP_BYTES = 0x90, LAMPS_PER_TILE = 16 };

static inline uint32_t lamps_u32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static inline float lamps_f(const uint8_t *p) { uint32_t u = lamps_u32(p); float f; memcpy(&f, &u, 4); return f; }
static inline void lamps_w(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

/* All of these as the game keeps them, lowest byte first.
 * view: the block with the camera. From byte 0x90 the 3 rows that turn the world to face the camera, 0x1B0: nearest and furthest distance,
 *       angle of view from bottom to top, width / height; 0x1C4: height of the picture
 * lamps: 32 of 0x90 bytes. 0: kind (0 shines everywhere, 1 a bulb, 2 a cone), 4: switched on, 0x30: place, 0x40: direction, 0x80: reach, 0x84 and 0x88: cosines of the cone
 * size: 2, 3 or 4 for tiles of 32, 64 or 80 pixels
 * lists: 16 numbers for each tile; counts: 1 for each */
static inline void lamps_sort(const uint8_t *view, const uint8_t *lamps, uint32_t size, uint32_t across, uint32_t down, uint8_t *lists, uint8_t *counts) {
    struct { int kind; uint32_t number; float at[3], to[3], end[3], reach, wide, dd; } L[LAMPS];
    int n = 0;
    for (uint32_t i = 0; i < LAMPS; i++) {
        const uint8_t *p = lamps + i * LAMP_BYTES;
        uint32_t kind = lamps_u32(p);
        if (!lamps_u32(p + 4) || kind > 2) continue;
        L[n].kind = (int)kind; L[n].number = i;
        L[n].reach = lamps_f(p + 0x80);
        L[n].dd = 0;
        for (int r = 0; r < 3; r++) {
            const uint8_t *row = view + 0x90 + 16 * r;
            float m[4];
            for (int c = 0; c < 4; c++) m[c] = lamps_f(row + 4 * c);
            L[n].at[r] = lamps_f(p + 0x30) * m[0] + lamps_f(p + 0x34) * m[1] + lamps_f(p + 0x38) * m[2] + lamps_f(p + 0x3C) * m[3];
            L[n].to[r] = lamps_f(p + 0x40) * m[0] + lamps_f(p + 0x44) * m[1] + lamps_f(p + 0x48) * m[2];
            L[n].end[r] = L[n].at[r] + L[n].to[r] * L[n].reach;
            L[n].dd += L[n].to[r] * L[n].to[r];
        }
        if (kind == 2) {                                /* how wide the cone is at its end. The angle is worked out the way the game does it */
            float a = lamps_f(p + 0x84), b = lamps_f(p + 0x88), x = a < b ? a : b, t = fabsf(x);
            float angle = (((t * -0.018729299306869507f + 0.07426100224256516f) * t - 0.2121143937110901f) * t + 1.5707287788391113f) * sqrtf(1 - t);
            if (x < 0) angle = 3.1415927410125732f - angle;
            L[n].wide = L[n].reach * sinf(angle) / cosf(angle);
        }
        n++;
    }
    float nearest = lamps_f(view + 0x1B0), furthest = lamps_f(view + 0x1B4), half = lamps_f(view + 0x1B8) * 0.5f, aspect = lamps_f(view + 0x1BC);
    float c = cosf(half) / sinf(half), step = (size == 2 ? 32.0f : size == 3 ? 64.0f : size == 4 ? 80.0f : 1.0f) * 2 / lamps_f(view + 0x1C4);
    for (uint32_t y = 0; y < down; y++) {
        float y0 = step * (float)y, y1 = step * (float)(y + 1);
        y0 = (y0 < 2 ? y0 : 2) - 1; y1 = (y1 < 2 ? y1 : 2) - 1;
        for (uint32_t x = 0; x < across; x++) {
            float x0 = step * (float)x, x1 = step * (float)(x + 1), most = 2 * aspect;
            x0 = (x0 < most ? x0 : most) - aspect; x1 = (x1 < most ? x1 : most) - aspect;
            float a = 1 / sqrtf(c * c + x0 * x0), b = 1 / sqrtf(c * c + x1 * x1), d = 1 / sqrtf(c * c + y0 * y0), e = 1 / sqrtf(c * c + y1 * y1);
            const float side[6][4] = {                  /* the six sides of what is seen through the tile, facing inwards */
                { c * a, 0, x0 * a, 0 }, { -c * b, 0, -x1 * b, 0 }, { 0, c * d, y0 * d, 0 }, { 0, -c * e, -y1 * e, 0 }, { 0, 0, -1, -nearest }, { 0, 0, 1, furthest } };
            uint32_t tile = y * across + x, count = 0;
            for (int i = 0; i < n && count < LAMPS_PER_TILE; i++) {
                bool out = false;
                for (int s = 0; s < 6 && !out && L[i].kind; s++) {
                    const float *N = side[s];
                    float at = N[0] * L[i].at[0] + N[1] * L[i].at[1] + N[2] * L[i].at[2] + N[3];
                    if (L[i].kind == 1) { out = at < -L[i].reach; continue; }
                    if (!(at < 0)) continue;
                    float end = N[0] * L[i].end[0] + N[1] * L[i].end[1] + N[2] * L[i].end[2] + N[3];
                    if (!(end < 0)) continue;
                    float dn = N[0] * L[i].to[0] + N[1] * L[i].to[1] + N[2] * L[i].to[2];
                    out = end + L[i].wide * (L[i].dd - dn * dn) < 0;     /* the point of the round end that is furthest in */
                }
                if (!out) lamps_w(lists + (tile * LAMPS_PER_TILE + count++) * 4, L[i].number);
            }
            lamps_w(counts + tile * 4, count);
        }
    }
}

/* The game asks for each side of a tile alone whether a lamp lies beyond it, so many tiles list lamps that don't reach them. This takes out those that surely
 * don't: what is seen through the tile is cut into slices, front to back over the reach of the lamp, and a ball around each slice is held against the reach and the
 * cone. A lamp gives exactly 0 beyond its reach and outside its cone, so the picture stays the same. The order of the others stays, too.
 * Same arguments as above, after it. Returns how many were taken out */
enum { LAMP_SLICES = 16 };
static inline uint32_t lamps_trim(const uint8_t *view, const uint8_t *lamps, uint32_t size, uint32_t across, uint32_t down, uint8_t *lists, uint8_t *counts) {
    struct { uint32_t kind; float at[3], to[3], reach, cosine, sine; } L[LAMPS];
    for (uint32_t i = 0; i < LAMPS; i++) {
        const uint8_t *p = lamps + i * LAMP_BYTES;
        L[i].kind = lamps_u32(p + 4) ? lamps_u32(p) : 0;
        if (L[i].kind != 1 && L[i].kind != 2) { L[i].kind = 0; continue; }
        float a = lamps_f(p + 0x84), b = lamps_f(p + 0x88), n = 0;
        L[i].reach = lamps_f(p + 0x80);
        L[i].cosine = a < b ? a : b;
        for (int r = 0; r < 3; r++) {
            float m[4];
            for (int c = 0; c < 4; c++) m[c] = lamps_f(view + 0x90 + 16 * r + 4 * c);
            L[i].at[r] = lamps_f(p + 0x30) * m[0] + lamps_f(p + 0x34) * m[1] + lamps_f(p + 0x38) * m[2] + lamps_f(p + 0x3C) * m[3];
            L[i].to[r] = lamps_f(p + 0x40) * m[0] + lamps_f(p + 0x44) * m[1] + lamps_f(p + 0x48) * m[2];
            n += L[i].to[r] * L[i].to[r];
        }
        if (L[i].kind == 2) {                           /* (a direction that isn't of length 1, or a cone wider than half of everything: as a bulb) */
            if (n > 0.999f && n < 1.001f && L[i].cosine > 0 && L[i].cosine < 1) L[i].sine = sqrtf(1 - L[i].cosine * L[i].cosine); else L[i].kind = 1;
        }
        if (!(L[i].reach > 0)) L[i].kind = 0;
    }
    float nearest = lamps_f(view + 0x1B0), furthest = lamps_f(view + 0x1B4), half = lamps_f(view + 0x1B8) * 0.5f, aspect = lamps_f(view + 0x1BC);
    float c = sinf(half) / cosf(half), step = (size == 2 ? 32.0f : size == 3 ? 64.0f : size == 4 ? 80.0f : 1.0f) * 2 / lamps_f(view + 0x1C4);
    uint32_t taken = 0;
    for (uint32_t y = 0; y < down; y++) {
        float y0 = step * (float)y, y1 = step * (float)(y + 1);
        y0 = (y0 < 2 ? y0 : 2) - 1; y1 = (y1 < 2 ? y1 : 2) - 1;
        for (uint32_t x = 0; x < across; x++) {
            float x0 = step * (float)x, x1 = step * (float)(x + 1), most = 2 * aspect;
            x0 = (x0 < most ? x0 : most) - aspect; x1 = (x1 < most ? x1 : most) - aspect;
            const float mx = (x0 + x1) * 0.5f * c, my = (y0 + y1) * 0.5f * c, wx = (x1 - x0) * 0.5f * c, wy = (y1 - y0) * 0.5f * c;       /* for each step away: the middle, half the width */
            uint8_t *list = lists + (y * across + x) * LAMPS_PER_TILE * 4;
            uint32_t count = lamps_u32(counts + (y * across + x) * 4), left = 0;
            for (uint32_t k = 0; k < count && k < LAMPS_PER_TILE; k++) {
                uint32_t i = lamps_u32(list + 4 * k);
                bool lit = i >= LAMPS || !L[i].kind;
                if (!lit) {
                    float from = -L[i].at[2] - L[i].reach, to = -L[i].at[2] + L[i].reach;
                    from = (from > nearest ? from : nearest) * 0.999f; to = (to < furthest ? to : furthest) * 1.001f;
                    float h = (to - from) * (0.5f / LAMP_SLICES);
                    for (int z = 0; z < LAMP_SLICES && !lit && h >= 0; z++) {
                        float d = from + h * (float)(2 * z + 1), far_ = d + h;
                        float sx = wx * far_ + fabsf(mx) * h, sy = wy * far_ + fabsf(my) * h;
                        float ball = sqrtf(sx * sx + sy * sy + h * h) * 1.001f + 0.002f;
                        float vx = mx * d - L[i].at[0], vy = my * d - L[i].at[1], vz = -d - L[i].at[2], dd = vx * vx + vy * vy + vz * vz, all = L[i].reach * 1.001f + ball;
                        if (dd > all * all) continue;
                        if (L[i].kind == 1 || dd <= ball * ball) { lit = true; continue; }
                        float along = vx * L[i].to[0] + vy * L[i].to[1] + vz * L[i].to[2], side = dd - along * along;
                        lit = L[i].cosine * sqrtf(side > 0 ? side : 0) - L[i].sine * along <= ball;
                    }
                }
                if (lit) { if (left != k) lamps_w(list + 4 * left, i); left++; } else taken++;
            }
            if (left != count) lamps_w(counts + (y * across + x) * 4, left);
        }
    }
    return taken;
}
