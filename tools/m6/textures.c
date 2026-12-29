// The pixel work of textures.py: one texture smaller, and in a format the Wii U's GPU can read. Same layout as before (the Switch's).
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "bc.h"
#include "nvn/astc.h"
#include "nvn/nvn.h"
#include <math.h>
#include <stdlib.h>

uint8_t *g_guest_base;                                  // (nvn.h wants one)

// ---- BC1 and BC3: 4x4 pixels in 8 or 16 bytes

static int q565(const float *c) {
    int v[3], most[3] = { 31, 63, 31 };
    for (int i = 0; i < 3; i++) { v[i] = (int)(c[i] * (float)most[i] / 255.f + 0.5f); if (v[i] < 0) v[i] = 0; if (v[i] > most[i]) v[i] = most[i]; }
    return v[0] << 11 | v[1] << 5 | v[2];
}
static void d565(int q, int *c) {
    int r = q >> 11, g = q >> 5 & 63, b = q & 31;
    c[0] = r << 3 | r >> 2; c[1] = g << 2 | g >> 4; c[2] = b << 3 | b >> 2;
}
static int pick(const uint8_t *px, int a, int b, uint32_t *bits) {      // the best of the four colors for each pixel; the error
    int p[4][3], err = 0;
    d565(a, p[0]); d565(b, p[1]);
    for (int i = 0; i < 3; i++) { p[2][i] = (2 * p[0][i] + p[1][i]) / 3; p[3][i] = (p[0][i] + 2 * p[1][i]) / 3; }
    *bits = 0;
    for (int k = 0; k < 16; k++) {
        int best = 1 << 30, at = 0;
        for (int j = 0; j < 4; j++) {
            int e = 0;
            for (int i = 0; i < 3; i++) { int d = px[4 * k + i] - p[j][i]; e += d * d; }
            if (e < best) { best = e; at = j; }
        }
        err += best;
        *bits |= (uint32_t)at << 2 * k;
    }
    return err;
}
static void color_block(const uint8_t *px, uint8_t *out) {
    float mean[3] = { 0 }, cov[6] = { 0 }, v[3] = { 1, 1, 1 };
    for (int k = 0; k < 16; k++) for (int i = 0; i < 3; i++) mean[i] += px[4 * k + i] / 16.f;
    for (int k = 0; k < 16; k++) {
        float r = px[4 * k] - mean[0], g = px[4 * k + 1] - mean[1], b = px[4 * k + 2] - mean[2];
        cov[0] += r * r; cov[1] += r * g; cov[2] += r * b; cov[3] += g * g; cov[4] += g * b; cov[5] += b * b;
    }
    for (int n = 0; n < 8; n++) {                       // the direction in which the colors differ most
        float x = v[0] * cov[0] + v[1] * cov[1] + v[2] * cov[2], y = v[0] * cov[1] + v[1] * cov[3] + v[2] * cov[4], z = v[0] * cov[2] + v[1] * cov[4] + v[2] * cov[5];
        float l = sqrtf(x * x + y * y + z * z);
        if (l < 1e-6f) break;
        v[0] = x / l; v[1] = y / l; v[2] = z / l;
    }
    float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), lo = 1e9f, hi = -1e9f, c0[3], c1[3];
    for (int i = 0; i < 3; i++) v[i] /= l;
    for (int k = 0; k < 16; k++) {
        float t = 0;
        for (int i = 0; i < 3; i++) t += (px[4 * k + i] - mean[i]) * v[i];
        if (t < lo) lo = t;
        if (t > hi) hi = t;
    }
    for (int i = 0; i < 3; i++) { c0[i] = mean[i] + hi * v[i]; c1[i] = mean[i] + lo * v[i]; }
    int a = q565(c0), b = q565(c1);
    uint32_t bits;
    int err = pick(px, a, b, &bits);
    for (int round = 0; round < 3; round++) {           // better ends for the choice that was made (least squares)
        static const float w[4] = { 1, 0, 2 / 3.f, 1 / 3.f };
        float aa = 0, ab = 0, bb = 0, ax[3] = { 0 }, bx[3] = { 0 };
        for (int k = 0; k < 16; k++) {
            float s = w[bits >> 2 * k & 3], t = 1 - s;
            aa += s * s; ab += s * t; bb += t * t;
            for (int i = 0; i < 3; i++) { ax[i] += s * px[4 * k + i]; bx[i] += t * px[4 * k + i]; }
        }
        float det = aa * bb - ab * ab;
        if (fabsf(det) < 1e-4f) break;
        for (int i = 0; i < 3; i++) { c0[i] = (ax[i] * bb - bx[i] * ab) / det; c1[i] = (bx[i] * aa - ax[i] * ab) / det; }
        int a2 = q565(c0), b2 = q565(c1);
        uint32_t bits2;
        int e = pick(px, a2, b2, &bits2);
        if (e >= err) break;
        err = e; a = a2; b = b2; bits = bits2;
    }
    if (a < b) { int t = a; a = b; b = t; bits ^= 0x55555555; }         // (the bigger first means: no see-through pixels)
    else if (a == b) bits = 0;
    out[0] = (uint8_t)a; out[1] = (uint8_t)(a >> 8); out[2] = (uint8_t)b; out[3] = (uint8_t)(b >> 8);
    for (int i = 0; i < 4; i++) out[4 + i] = (uint8_t)(bits >> 8 * i);
}
static void alpha_block(const uint8_t *px, uint8_t *out) {
    int lo = 255, hi = 0, p[8];
    for (int k = 0; k < 16; k++) { int a = px[4 * k + 3]; if (a < lo) lo = a; if (a > hi) hi = a; }
    p[0] = hi; p[1] = lo;
    for (int i = 1; i < 7; i++) p[i + 1] = ((7 - i) * hi + i * lo) / 7;
    uint64_t bits = 0;
    for (int k = 0; k < 16 && hi > lo; k++) {
        int best = 999, at = 0;
        for (int i = 0; i < 8; i++) { int d = abs(px[4 * k + 3] - p[i]); if (d < best) { best = d; at = i; } }
        bits |= (uint64_t)at << 3 * k;
    }
    out[0] = (uint8_t)hi; out[1] = (uint8_t)lo;
    for (int i = 0; i < 6; i++) out[2 + i] = (uint8_t)(bits >> 8 * i);
}
void encode(const uint8_t *px, uint32_t w, uint32_t h, int alpha, uint8_t *out) {
    for (uint32_t y = 0; y < h; y += 4)
        for (uint32_t x = 0; x < w; x += 4) {
            uint8_t b[64];
            for (uint32_t k = 0; k < 16; k++) {
                uint32_t u = x + k % 4 < w ? x + k % 4 : w - 1, v = y + k / 4 < h ? y + k / 4 : h - 1;
                memcpy(b + 4 * k, px + 4 * (v * w + u), 4);
            }
            if (alpha) { alpha_block(b, out); out += 8; }
            color_block(b, out);
            out += 8;
        }
}

static uint8_t *half(uint8_t *px, uint32_t *w, uint32_t *h) {   // every 2x2 pixels become one; see-through ones count less for the color
    uint32_t a = *w > 1 ? *w / 2 : 1, b = *h > 1 ? *h / 2 : 1;
    uint8_t *out = malloc((size_t)a * b * 4);
    for (uint32_t y = 0; y < b; y++)
        for (uint32_t x = 0; x < a; x++) {
            uint32_t s[4] = { 0 }, n = 0;
            for (int k = 0; k < 4; k++) {
                uint32_t u = 2 * x + (k & 1), v = 2 * y + (k >> 1);
                const uint8_t *p = px + 4 * ((size_t)(v < *h ? v : *h - 1) * *w + (u < *w ? u : *w - 1));
                for (int i = 0; i < 3; i++) s[i] += p[i] * (p[3] + 1u);
                s[3] += p[3]; n += p[3] + 1u;
            }
            uint8_t *q = out + 4 * ((size_t)y * a + x);
            for (int i = 0; i < 3; i++) q[i] = (uint8_t)((s[i] + n / 2) / n);
            q[3] = (uint8_t)((s[3] + 2) / 4);
        }
    free(px);
    *w = a; *h = b;
    return out;
}

// info: format, width, height, layers, levels, block height; changed to the new ones. drop: how many times half as big.
// offsets: where the levels of the first layer are. The new size in bytes, 0: it can't, -1: nothing to do.
int64_t convert(const uint8_t *in, uint32_t info[6], uint32_t drop, uint8_t *out, uint64_t room, uint64_t *offsets) {
    TexDesc d = { 0 };
    TexShape s, t;
    uint32_t f = info[0];
    int astc = f >= 0x79 && f <= 0x94, bc7 = f == 0x4F || f == 0x50;
    d.width = (int32_t)info[1]; d.height = (int32_t)info[2]; d.depth = 1; d.levels = info[4]; d.format = f; d.samples = 0;
    d.target = info[3] == 6 ? TARGET_CUBE : TARGET_2D;
    d.block_height_log2 = info[5];
    if (d.levels > 1 && drop >= d.levels) drop = d.levels - 1;
    if (!drop && !astc && !bc7) return -1;
    tex_shape(&d, &s);
    uint8_t *px[16] = { 0 };
    if (astc || bc7) {                                  // decoded first
        int see = 0;
        if (info[3] != 1) return 0;
        uint32_t skip = d.levels > 1 ? drop : 0;
        for (uint32_t m = skip; m < d.levels; m++) {
            LevelShape l = tex_level(&s, m);
            uint32_t all[6] = { 0, 0, 0, l.wb, l.hb, 1 };
            uint8_t *b = malloc((size_t)l.wb * l.hb * 16);
            px[m] = malloc((size_t)l.width * l.height * 4);
            tex_copy_level((uint8_t *)in + l.offset, b, &s, &l, all, l.wb * 16, (uint64_t)l.wb * l.hb * 16, 1);
            if (astc) astc_decode(b, l.wb * 16, l.width, l.height, s.fmt->bw, s.fmt->bh, f >= 0x87, px[m], l.width * 4);
            else bc_decode(BC7, b, l.wb * 16, l.width, l.height, px[m], l.width * 4);
            free(b);
        }
        if (d.levels == 1) for (uint32_t w = info[1], h = info[2], k = 0; k < drop; k++) px[0] = half(px[0], &w, &h);
        for (uint32_t m = skip; m < d.levels; m++) {
            uint32_t w = info[1] >> (d.levels > 1 ? m : drop), h = info[2] >> (d.levels > 1 ? m : drop);
            for (size_t k = 0; k < (size_t)(w ? w : 1) * (h ? h : 1); k++) see |= px[m][4 * k + 3] < 250;
        }
        int srgb = f >= 0x87 || f == 0x50;
        d.format = see ? srgb ? 0x48 : 0x44 : srgb ? 0x46 : 0x42;
    }
    uint32_t skip = d.levels > 1 ? drop : 0;
    d.width = info[1] >> drop ? (int32_t)(info[1] >> drop) : 1;
    d.height = info[2] >> drop ? (int32_t)(info[2] >> drop) : 1;
    d.levels -= skip;
    uint32_t hb = ((uint32_t)d.height + nvn_format(d.format)->bh - 1u) / nvn_format(d.format)->bh;
    if (d.block_height_log2 > 4) d.block_height_log2 = 4;
    while (d.block_height_log2 > 0 && (8u << (d.block_height_log2 - 1)) >= hb) d.block_height_log2--;
    if (astc || bc7) for (d.block_height_log2 = 0; d.block_height_log2 < 4 && (8u << d.block_height_log2) < hb; d.block_height_log2++) ;
    tex_shape(&d, &t);
    uint64_t from = tex_layer_size(&s), to = tex_layer_size(&t);
    if (to * t.layers > room) return 0;
    memset(out, 0, to * t.layers);
    for (uint32_t m = 0; m < d.levels; m++) {
        LevelShape a = tex_level(&s, m + skip), b = tex_level(&t, m);
        uint32_t all[6] = { 0, 0, 0, b.wb, b.hb, 1 };
        size_t row = (size_t)b.wb * t.fmt->bytes;
        uint8_t *lin = malloc(row * b.hb);
        offsets[m] = b.offset;
        for (uint32_t k = 0; k < t.layers; k++) {
            if (astc || bc7) encode(px[m + skip], b.width, b.height, t.fmt->bytes == 16, lin);
            else if (a.wb != b.wb || a.hb != b.hb) { free(lin); return 0; }
            else tex_copy_level((uint8_t *)in + k * from + a.offset, lin, &s, &a, all, row, row * b.hb, 1);
            tex_copy_level(out + k * to + b.offset, lin, &t, &b, all, row, row * b.hb, 0);
        }
        free(lin);
    }
    for (int m = 0; m < 16; m++) free(px[m]);
    info[0] = d.format; info[1] = (uint32_t)d.width; info[2] = (uint32_t)d.height; info[4] = d.levels; info[5] = d.block_height_log2;
    return (int64_t)(to * t.layers);
}
