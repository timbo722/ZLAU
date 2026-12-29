// Finds pictures that don't belong between the one before and the one after: something is dark (or bright) in one or two of them and then back as it was.
// ZLAU_DARK=first,last (or 1: all; first,last,1: the run ends after the last one). Of each picture 160x90 points are looked at. The log says where it came back, and what was done to the pictures
// the GPU draws into at that time (dark_note). With ZLAU_RESULT the first 40 pictures in which much turned dark at once are saved, too: TAG_dark_NUMBER.bmp
// Works on the console and in Cemu. It waits for the graphics chip in each picture, so it says nothing about speed.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "gpu_wiiu.h"
#include <coreinit/cache.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { WIDE = 160, HIGH = 90, POINTS = WIDE * HIGH, NOTES = 6144, KEPT = 4, SIDE = 10 };
static int first, last = 1 << 30, ends;
bool dark_on(void) {
    static int on = -1;
    if (on < 0) { const char *s = getenv("ZLAU_DARK"); on = s && *s != '0'; if (on && strchr(s, ',')) sscanf(s, "%d,%d,%d", &first, &last, &ends); }
    return on;
}
static struct { uint32_t frame; char text[180]; } notes[NOTES];
static uint32_t nnotes, nsaid;
void dark_note(const char *format, ...) {
    if (!dark_on()) return;
    uint32_t k = nnotes++ % NOTES;
    va_list a;
    va_start(a, format);
    vsnprintf(notes[k].text, sizeof notes[k].text, format, a);
    va_end(a);
    notes[k].frame = gpu_frame;
    static uint32_t told;
    static int all = -1;                                // ZLAU_DARK_ALL=1: also every picture that is made or given up, at once
    if (all < 0) all = getenv("ZLAU_DARK_ALL") != NULL;
    if (((*format == 'R' || *format == 'C') && told++ < 400) || (all && *format != 's')) printf("dark: [%d] %s\n", (int)gpu_frame - 1000, notes[k].text);      // (READS or COPIES something that isn't right)
}
static void notes_say(uint32_t from) {                  // from that picture on, each only once
    if (nnotes - nsaid > NOTES) nsaid = nnotes - NOTES;
    for (; nsaid != nnotes; nsaid++) if (notes[nsaid % NOTES].frame >= from) printf("dark:   [%d] %s\n", (int)notes[nsaid % NOTES].frame - 1000, notes[nsaid % NOTES].text);
}

static uint8_t light[KEPT][POINTS];                     // the last four pictures, [number % 4]
static bool look(const GX2Texture *t, uint8_t *to) {
    static GX2ColorBuffer b;
    if (!b.surface.image) {
        b.viewNumSlices = 1;
        b.surface = (GX2Surface){ .dim = GX2_SURFACE_DIM_TEXTURE_2D, .width = WIDE, .height = HIGH, .depth = 1, .mipLevels = 1, .format = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                                  .use = (GX2SurfaceUse)(GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER), .tileMode = GX2_TILE_MODE_LINEAR_ALIGNED };
        GX2CalcSurfaceSizeAndAlignment(&b.surface);
        if (!(b.surface.image = gpu_alloc(b.surface.imageSize, b.surface.alignment))) return false;
        GX2InitColorBufferRegs(&b);
    }
    uint8_t *m = b.surface.image;
    DCInvalidateRange(m, b.surface.imageSize);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, m, b.surface.imageSize);
    GX2SetColorBuffer(&b, GX2_RENDER_TARGET_0);
    draw_picture(&shader_show, t, (float[4]){ 0, 0, 1, 1 }, (float[4]){ 0, 0, WIDE, HIGH }, false);
    GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, m, b.surface.imageSize);
    gpu_state();
    GX2DrawDone();
    DCInvalidateRange(m, b.surface.imageSize);
    for (uint32_t y = 0; y < HIGH; y++)
        for (uint32_t x = 0; x < WIDE; x++) { const uint8_t *p = m + (y * b.surface.pitch + x) * 4; *to++ = (uint8_t)((p[0] * 77u + p[1] * 150u + p[2] * 29u) >> 8); }
    return true;
}
// The steps on the way to a picture that turned dark: everything the graphics chip drew into for it, as it is now
static void steps_save(uint32_t number) {
    Image *h;
    for (uint32_t n = 0; (h = image_number(n)); n++) {
        if (h->depth || h->wrote_frame + 1 < gpu_frame || h->desc.width < 64) continue;
        TextureView v = { .set = VIEW_LEVELS, .num_levels = 1 };
        const GX2Texture *t = image_texture(h, &h->desc, &v, true);
        char name[200];
        snprintf(name, sizeof name, "%s_step_%05u_%u_%08x_%08x_%ux%u_%x.bmp", getenv("ZLAU_RESULT"), (unsigned)number, (unsigned)(gpu_frame - h->wrote_frame), (unsigned)h->address,
                 (unsigned)h->surface.image, (unsigned)h->desc.width, (unsigned)h->desc.height, (unsigned)h->desc.format);
        if (t) gpu_save(t, (float[4]){ 0, 1, 1, 0 }, name);
    }
    gpu_state();
}
void wiiu_ended(int code);
void dark_picture(const GX2Texture *t, uint32_t number) {
    if (dark_on() && ends && (int)number > last) { ends = 0; wiiu_ended(0); }
    static uint32_t seen, saved, odd;
    if (!dark_on() || (int)number < first || (int)number > last || !look(t, light[number % KEPT])) return;
    if (seen++ < KEPT) return;
    const uint8_t *now = light[number % KEPT];
    uint32_t turned = 0, sum = 0;
    for (int i = 0; i < POINTS; i++) { uint8_t b = light[(number - 1) % KEPT][i]; sum += now[i]; turned += b > 24 && now[i] * 2 < b; }
    if (turned > (saved < 8 ? POINTS / 50 : POINTS / 5)) {        // (a few small ones, then room is kept for the large ones)
        printf("dark: [%u] %u of 1000 points turned dark at once, the average is now %u\n", (unsigned)number, (unsigned)(turned * 1000 / POINTS), (unsigned)(sum / POINTS));
        if (saved < 40 && getenv("ZLAU_RESULT")) {
            char name[200];
            saved++;
            snprintf(name, sizeof name, "%s_dark_%05u.bmp", getenv("ZLAU_RESULT"), (unsigned)number);
            gpu_save(t, (float[4]){ 0, 0, 1, 1 }, name);
            static int whole;
            if (turned > POINTS / 5 && whole++ < 2) { notes_say(gpu_frame - 40); steps_save(number); }
        }
    }
    for (uint32_t n = 1; n <= 2; n++) {                 // one or two pictures that are different from both neighbours, which are alike
        uint32_t dark = 0, bright = 0, most = 0;
        for (uint32_t by = 0; by < HIGH; by += SIDE)    // by the average of blocks of 10x10 points: single ones change all the time when the grass goes by
            for (uint32_t bx = 0; bx < WIDE; bx += SIDE) {
                int a[4];
                for (uint32_t k = 0; k <= n + 1; k++) {
                    a[k] = 0;
                    for (uint32_t y = by; y < by + SIDE; y++) for (uint32_t x = bx; x < bx + SIDE; x++) a[k] += light[(number - k) % KEPT][y * WIDE + x];
                }
                int low = a[0] < a[n + 1] ? a[0] : a[n + 1], high = a[0] + a[n + 1] - low;
                bool less = high - low < 4 * SIDE * SIDE, more = less;
                for (uint32_t k = 1; k <= n; k++) {
                    int under = (low - a[k]) / (SIDE * SIDE), over_ = (a[k] - high) / (SIDE * SIDE);
                    less &= under >= 32; more &= over_ >= 32;            // (a menu that fades in or out makes uneven steps of up to 26)
                    if ((less && under > (int)most) || (more && over_ > (int)most)) most = (uint32_t)(less ? under : over_);
                }
                dark += less; bright += more;
            }
        if (dark + bright < 3) continue;
        odd++;
        printf("dark: FLICKER %u in picture%s %u: of 144 parts %u were darker and %u brighter, by up to %u of 255, and then as before\n", (unsigned)odd, n > 1 ? "s from" : "", (unsigned)(number - n), (unsigned)dark, (unsigned)bright, (unsigned)most);
        notes_say(gpu_frame - n - 1);
        break;
    }
}
