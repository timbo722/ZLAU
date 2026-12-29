// The frame counter: a rounded dark pill in a corner, as in ZLAA and with its settings: LAA_SHOW_FPS=1, LAA_FPS_CORNER=0 bottom left, 1 bottom right,
// 2 top left, 3 top right. The processor paints it when the number changes, at most twice a second; the chip lays it over each picture.
// From ZLAA (Copyright (c) 2026 timbo722, MIT: see licenses/ZLAA-LICENSE): the look, the painting and the counting. New here: the Wii U side.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "gpu_wiiu.h"
#include "osd_font.h"
#include <coreinit/time.h>
#include <gx2/mem.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIDE 128u
#define HIGH 32u
#define PILL 30
#define MARGIN 12
static GX2Texture pill[2];                              // (two, in turns: the chip may still read the last one)
static uint32_t now, wide;

static void blend(uint32_t *d, const uint8_t c[3], float a) {        // colors already multiplied by how solid they are, laid over what is there
    if (a <= 0) return;
    if (a > 1) a = 1;
    uint32_t v = *d, out = 0;
    for (int k = 0; k < 4; k++) {
        float there = (float)(v >> (24 - 8 * k) & 255), here = k < 3 ? c[k] * a : 255 * a;
        out |= (uint32_t)(here + there * (1 - a) + 0.5f) << (24 - 8 * k);
    }
    *d = out;
}
static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static uint32_t *at(int x, int y) { return (uint32_t *)pill[now].surface.image + (uint32_t)y * pill[now].surface.pitch + x; }
static int text(int x, int baseline, const OsdFont *f, const char *t, const uint8_t c[3], bool draw) {      // returns how wide it is
    int pen = x;
    for (; *t; t++) {
        const OsdGlyph *g = &f->glyphs[*t - 32];
        for (int j = 0; draw && j < g->h; j++)
            for (int i = 0; i < g->w; i++) {
                int px = pen + g->x0 + i, py = baseline + g->y0 + j;
                if (px >= 0 && px < (int)WIDE && py >= 0 && py < (int)HIGH) blend(at(px, py), c, f->bits[g->offset + (uint32_t)(j * g->w + i)] / 255.0f);
            }
        pen += g->advance;
    }
    return pen - x;
}
static void paint(int fps) {
    static const uint8_t light[3] = { 236, 231, 214 }, gold[3] = { 233, 196, 106 }, dark[3] = { 11, 12, 9 };
    const OsdFont *number = &osd_fonts[1], *label = &osd_fonts[0];
    char n[8];
    snprintf(n, sizeof n, "%d", fps);
    now ^= 1;
    int a = text(0, 0, number, n, light, false), b = text(0, 0, label, "FPS", gold, false), w = 12 + a + 4 + b + 12;
    float r = PILL * 0.5f;
    memset(pill[now].surface.image, 0, pill[now].surface.imageSize);
    for (int y = 0; y < PILL; y++)
        for (int x = 0; x < w; x++) {
            float cx = (float)x + 0.5f, cy = (float)y + 0.5f, dx = cx < r ? r - cx : cx > (float)w - r ? cx - ((float)w - r) : 0, dy = cy - r;
            float d = sqrtf(dx * dx + dy * dy), inside = clamp01(r - d);
            blend(at(x, y), dark, inside * 0.78f);
            blend(at(x, y), gold, (inside - clamp01(r - 1.3f - d)) * 0.35f);
        }
    int base = (PILL + number->glyphs['0' - 32].h) / 2;
    text(12, base, number, n, light, true);
    text(12 + a + 4, base, label, "FPS", gold, true);
    wide = (uint32_t)w;
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, pill[now].surface.image, pill[now].surface.imageSize);
}
void counter_draw(void) {                               // over the picture in the color buffer that is set, 1280x720
    static int on = -1, corner, frames, shown = -1;
    static OSTime since;
    if (on < 0) {
        on = getenv("LAA_SHOW_FPS") && atoi(getenv("LAA_SHOW_FPS"));
        corner = getenv("LAA_FPS_CORNER") ? atoi(getenv("LAA_FPS_CORNER")) & 3 : 0;
        since = OSGetSystemTime();
        for (int k = 0; k < 2 && on; k++) {
            GX2Texture *t = &pill[k];
            t->surface = (GX2Surface){ .dim = GX2_SURFACE_DIM_TEXTURE_2D, .width = WIDE, .height = HIGH, .depth = 1, .mipLevels = 1, .format = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                                       .use = GX2_SURFACE_USE_TEXTURE, .tileMode = GX2_TILE_MODE_LINEAR_ALIGNED };
            GX2CalcSurfaceSizeAndAlignment(&t->surface);
            t->surface.image = gpu_alloc(t->surface.imageSize, t->surface.alignment);
            if (!t->surface.image) { on = 0; printf("counter: no memory\n"); }
            t->viewNumSlices = t->viewNumMips = 1;
            t->compMap = 0x00010203;
            GX2InitTextureRegs(t);
        }
    }
    if (!on) return;
    frames++;
    OSTime t = OSGetSystemTime() - since;
    if (t >= (OSTime)OSMillisecondsToTicks(500)) {
        int fps = (int)((float)frames * 1000.0f / (float)OSTicksToMilliseconds(t) + 0.5f);
        if (fps != shown) { paint(fps > 999 ? 999 : fps); shown = fps; }
        since += t;
        frames = 0;
    }
    if (!wide) return;                                  // (not before the first count)
    float x = corner & 1 ? 1280.0f - (float)wide - MARGIN : MARGIN, y = corner & 2 ? MARGIN : 720 - PILL - MARGIN;
    const float part[4] = { 0, 0, (float)wide / WIDE, (float)PILL / HIGH }, box[4] = { x, y, (float)wide, PILL };
    draw_over(&pill[now], part, box);
}
