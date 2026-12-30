// The game's drawing commands on the Wii U's GPU.
// Which state means what, and the order of things, was learned from ZLAA's draw.c (Copyright (c) 2026 timbo722, MIT: see licenses/ZLAA-LICENSE).
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "gpu_wiiu.h"
#include "compute.h"
#include "lamps.h"
#include "timing.h"
#include <coreinit/cache.h>
#include <stdio.h>
#include <stdlib.h>

enum { VERTEX, PIXEL, COMPUTE };
#define STAGE(s) ((s) == STAGE_COMPUTE ? COMPUTE : (s) <= STAGE_FRAGMENT ? (s) : 9)   // 9: a stage the game has no shaders for
static struct {
    ProgramRef program, compute;
    BlendState blend;
    uint32_t channel_mask;
    ColorState color;
    DepthStencilState ds;
    PolygonState polygon;
    VertexAttribState attrib[16];
    uint32_t nattribs;
    VertexStreamState stream[16];
    BufferRange vertex[16], uniform[3][14], storage[3][16];
    uint32_t texture[2][32];
    const DescriptorPool *textures, *samplers;
    RenderTargets targets;
    float viewport[4], depth_range[2], blend_color[4], polygon_offset[3];
    int32_t scissor[4];
    uint32_t stencil_ref[2], stencil_mask[2], stencil_value_mask[2], restart, restart_index, row, slice;
} st = { .channel_mask = ~0u, .depth_range = { 0, 1 }, .stencil_mask = { 255, 255 }, .stencil_value_mask = { 255, 255 } };

// For finding out why something jams the graphics chip (probe_why): the same draw without some of what it uses
static struct { uint32_t textures; bool tables, blending, tests, most, slant; } without;

static bool targets_set, state_set;                     // what the GPU has is what st says
static Image *color, *depth;
static uint32_t width, height;                          // of the targets
void draw_reset(void) { targets_set = state_set = false; }
static int flush_always = -1;

// ---- targets and state

static bool set_targets(void) {
    if (targets_set) return color || depth;
    image_flush();
    const RenderTargets *t = &st.targets;
    color = depth = NULL;
    width = height = 0;
    if (t->count > 1 && t->color[1].texture) gpu_warn("more than one color target", t->count);
    if (t->count && t->color[0].texture) {
        GX2ColorBuffer b;
        color = image_find(t->color[0].texture, true);
        if (color && !image_color(color, &t->color[0].view, &b)) color = NULL;
        if (color) {
            GX2SetColorBuffer(&b, GX2_RENDER_TARGET_0);
            width = color->shape.width >> b.viewMip; height = color->shape.height >> b.viewMip;
        }
    }
    if (t->depth.texture) {
        GX2DepthBuffer b;
        depth = image_find(t->depth.texture, true);
        if (depth && !image_depth(depth, &t->depth.view, &b)) depth = NULL;
        if (depth) {
            GX2SetDepthBuffer(&b);
            uint32_t w = depth->shape.width >> b.viewMip, h = depth->shape.height >> b.viewMip;
            if (!width || w < width) width = w;
            if (!height || h < height) height = h;
        }
    }
    targets_set = true;
    state_set = false;
    return color || depth;
}

static GX2BlendMode factor(uint32_t f) {
    static const uint8_t constant[4] = { GX2_BLEND_MODE_BLEND_FACTOR, GX2_BLEND_MODE_INV_BLEND_FACTOR, GX2_BLEND_MODE_CONSTANT_ALPHA, GX2_BLEND_MODE_INV_CONSTANT_ALPHA };
    return (GX2BlendMode)(f >= 1 && f <= 11 ? f - 1 : f >= 16 && f <= 19 ? f - 1 : f >= 97 && f <= 100 ? constant[f - 97] : GX2_BLEND_MODE_ONE);
}
static GX2BlendCombineMode equation(uint32_t e) {
    static const uint8_t t[6] = { GX2_BLEND_COMBINE_MODE_ADD, GX2_BLEND_COMBINE_MODE_ADD, GX2_BLEND_COMBINE_MODE_SUB, GX2_BLEND_COMBINE_MODE_REV_SUB, GX2_BLEND_COMBINE_MODE_MIN, GX2_BLEND_COMBINE_MODE_MAX };
    return (GX2BlendCombineMode)t[e < 6 ? e : 0];
}
static uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static void set_state(void) {
    if (state_set) return;
    state_set = true;
    uint32_t mask = color ? st.channel_mask & 15 : 0;
    bool blend = st.color.blend_enable & 1 && !without.blending;
    if (st.color.logic_op != 3 && st.color.logic_op) gpu_warn("logic op", st.color.logic_op);
    if (st.color.alpha_test > 0 && st.color.alpha_test != 8) gpu_warn("alpha test", st.color.alpha_test);
    GX2SetTargetChannelMasks((GX2ChannelMask)mask, 0, 0, 0, 0, 0, 0, 0);
    GX2SetColorControl(GX2_LOGIC_OP_COPY, blend, FALSE, mask != 0);
    if (blend) {
        GX2SetBlendControl(GX2_RENDER_TARGET_0, factor(st.blend.src_color), factor(st.blend.dst_color), equation(st.blend.eq_color), TRUE,
                           factor(st.blend.src_alpha), factor(st.blend.dst_alpha), equation(st.blend.eq_alpha));
        GX2SetBlendConstantColor(st.blend_color[0], st.blend_color[1], st.blend_color[2], st.blend_color[3]);
    }
    const DepthStencilState *d = &st.ds;
#define FUNC(x) (GX2CompareFunction)(((x) - 1) & 7)
    // The lighting pass only takes what has exactly the depth that the depth pass left. Its shaders work out the same place in another order, and the
    // last digit can differ: now and then a piece of a blade of grass stayed black. So: the same or nearer, and nearer by a hair.
    // (0.0000005: 0 of 74 pictures with black, 5 of 46 without, nothing else changed; with 0.00002 things behind others shone through.)
    static int from = -1, every = 100;                  // ZLAU_CLOSER=first,every: other sizes of it in turns, to see on the console which is enough
    if (from < 0 && (!getenv("ZLAU_CLOSER") || sscanf(getenv("ZLAU_CLOSER"), "%d,%d", &from, &every) != 2)) from = 0;
    static const float sizes[8] = { 0.0000005f, 0.000001f, 0.000002f, 0.000004f, 0.00001f, 0.00005f, 0.0005f, 0.005f };
    int turn = from && (int)gpu_frame - 1000 >= from ? ((int)gpu_frame - 1000 - from) / every % 8 : 0;
    const float closer = sizes[turn];
    bool near_enough = FUNC(d->depth_func) == GX2_COMPARE_FUNC_EQUAL;
    // ZLAU_ONLY=pixel shader (its first 8 digits),first,every: in turns, something else for its draws only: 0 as it is, 1 the depth never matters, 2 only what is
    // farther than the depth, 3 no culling, 4 what was drawn before is finished first, 5 nearer by 0.0005, 6 the depth never matters and no culling, 7 not drawn
    static uint32_t only, only_from, only_every;
    static bool only_asked;
    if (!only_asked) { only_asked = true; const char *s = getenv("ZLAU_ONLY"); if (s && sscanf(s, "%x,%u,%u", (unsigned *)&only, (unsigned *)&only_from, (unsigned *)&only_every) != 3) only = 0; }
    int odd = only && (uint32_t)(st.program.hash[1] >> 32) == only && gpu_frame - 1000 >= only_from ? (int)((gpu_frame - 1000 - only_from) / only_every % 8) : 0;
    if (odd == 4) { GX2DrawDone(); GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE), NULL, 0xFFFFFFFF); }
    if (only && (uint32_t)(st.program.hash[1] >> 32) == only) {
        static int told;
        if (told++ < 4) printf("only: vertex %08x, depth test %d write %d func %d, cull %d front %d, offset %d (%g %g), range %g to %g\n", (unsigned)(st.program.hash[0] >> 32), d->depth_test, d->depth_write,
                               d->depth_func, st.polygon.cull_face, st.polygon.front_face, st.polygon.offset_enables, st.polygon_offset[0], st.polygon_offset[1], st.depth_range[0], st.depth_range[1]);
    }
    bool tests = depth && !without.tests;
    GX2CompareFunction func = odd == 1 || odd == 6 ? GX2_COMPARE_FUNC_ALWAYS : odd == 2 ? GX2_COMPARE_FUNC_GREATER : odd == 7 ? GX2_COMPARE_FUNC_NEVER : near_enough ? GX2_COMPARE_FUNC_LEQUAL : FUNC(d->depth_func);
    GX2SetDepthStencilControl(tests && d->depth_test, tests && d->depth_test && d->depth_write, func, FALSE, FALSE,
                              GX2_COMPARE_FUNC_ALWAYS, GX2_STENCIL_FUNCTION_KEEP, GX2_STENCIL_FUNCTION_KEEP, GX2_STENCIL_FUNCTION_KEEP,
                              GX2_COMPARE_FUNC_ALWAYS, GX2_STENCIL_FUNCTION_KEEP, GX2_STENCIL_FUNCTION_KEEP, GX2_STENCIL_FUNCTION_KEEP);      // (the stencil: stencil_lets)
    const PolygonState *p = &st.polygon;
    bool offset = p->offset_enables & 4;
    if (p->polygon_mode && p->polygon_mode != 2) gpu_warn("polygon mode", p->polygon_mode);
    // The picture is upside down in memory, so the front sides go round the other way.
    GX2SetPolygonControl(p->front_face == 1 ? GX2_FRONT_FACE_CW : GX2_FRONT_FACE_CCW, p->cull_face & 1 && odd != 3 && odd != 6, p->cull_face >> 1 & 1 && odd != 3 && odd != 6, FALSE, GX2_POLYGON_MODE_TRIANGLE, GX2_POLYGON_MODE_TRIANGLE,
                         offset, offset, FALSE);
    if (offset) {                                       // (the chip counts slopes in sixteenths)
        uint32_t f = bits(st.polygon_offset[0] * 16), u = bits(st.polygon_offset[1]);
        GX2PolygonOffsetReg r = { f, u, f, u, bits(st.polygon_offset[2]) };
        GX2SetPolygonOffsetReg(&r);
    }
    GX2ViewportReg v;
    float n = st.depth_range[0], f = st.depth_range[1];
    GX2InitViewportReg(&v, st.viewport[0], st.viewport[1], st.viewport[2], st.viewport[3], n < f ? n : f, n < f ? f : n);
    v.pa_cl_vport_zscale = bits(f - n);                 // the game's depth goes from 0 to 1, not from -1
    v.pa_cl_vport_zoffset = bits(near_enough ? n - (odd == 5 ? 0.0005f : closer) : n);
    GX2SetViewportReg(&v);
    int32_t x = st.scissor[0], y = st.scissor[1], x1 = x + st.scissor[2], y1 = y + st.scissor[3];
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > (int32_t)width) x1 = (int32_t)width;
    if (y1 > (int32_t)height) y1 = (int32_t)height;
    if (x1 < x) x1 = x;
    if (y1 < y) y1 = y;
    GX2SetScissor((uint32_t)x, (uint32_t)y, (uint32_t)(x1 - x), (uint32_t)(y1 - y));
    GX2SetPrimitiveRestartIndex(st.restart ? st.restart_index : 0xFFFFFFFF);
}

// ---- what the shaders read

static void block(int stage, uint32_t at, uint32_t size, const void *p) {
    if (stage == VERTEX) GX2SetVertexUniformBlock(at, size, p); else GX2SetPixelUniformBlock(at, size, p);
}
static const GX2Sampler *nearest(void) {
    static const SamplerDesc d = { .wrap = { 0, 0, 0 } };
    return sampler_find(&d);
}
static const GX2Texture *table_at[2];                   // (the last one of each stage, for trace_inputs)
static void data_block(int stage, uint32_t unit, const GX2Texture *t) {
    table_at[stage == VERTEX ? 0 : 1] = t;
    if (stage == VERTEX) { GX2SetVertexTexture(t, unit); GX2SetVertexSampler(data_sampler(t), unit); }
    else { GX2SetPixelTexture(t, unit); GX2SetPixelSampler(data_sampler(t), unit); }
}
static void w32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

// Most things drawn read the same tables as the one before. What was copied for the GPU is kept until something may have changed the game's memory:
// a new job, or a command that writes there. (Real Wii U, house: copying them for every draw took 15 of 33 ms.) ZLAU_KEEP_COPIES=0: always copy
static struct { uint32_t address, size, whole; const void *p; } kept[512];        // whole: 0 for a data texture
static uint32_t kept_n;
static struct { uint32_t which; BufferRange r[16], first; uint32_t offset[16]; const GX2Texture *t; } packed[32];
static uint32_t packed_n;
static struct { uint32_t at[2][16], size[2][16]; uint8_t *p; } driver_last;
static bool keeping(void) { static int on = -1; if (on < 0) on = !getenv("ZLAU_KEEP_COPIES") || atoi(getenv("ZLAU_KEEP_COPIES")); return on && !AB_OFF("copies"); }
void copies_forget(void) {
    if (kept_n) memset(kept, 0, sizeof kept);
    kept_n = packed_n = 0;
    driver_last.p = NULL;
}
// The place for a copy: *found says whether it is there already
static const void **kept_at(uint32_t address, uint32_t size, uint32_t whole, bool *found) {
    static const void *none;
    *found = false;
    if (!address || !keeping()) return &none;
    for (uint32_t k = 0, h = (address >> 4 ^ address >> 13 ^ size * 7 ^ whole) % 512; k < 8; k++, h = (h + 1) % 512) {
        if (kept[h].p && (kept[h].address != address || kept[h].size != size || kept[h].whole != whole)) continue;
        *found = kept[h].p;
        if (!*found) { kept[h].address = address; kept[h].size = size; kept[h].whole = whole; kept_n++; }
        return &kept[h].p;
    }
    return &none;
}

// The storage buffers of a stage, packed one after the other. offset[i]: where each went (~0: not there). first: a buffer of constants that goes before them, for shaders with so many
// pictures that there is only one place left for both (tools/m6/more.py)
static void storage_texture(int stage, uint32_t unit, uint32_t which, BufferRange first, uint32_t offset[16]) {
    if (!first.address) first.size = 0;
    if (first.size > 0x10000) first.size = 0x10000;
    uint32_t total = UP(first.size, 16), n[16];
    for (uint32_t k = 0; k < packed_n; k++)
        if (packed[k].which == which && packed[k].first.address == first.address && packed[k].first.size == first.size && !memcmp(packed[k].r, st.storage[stage], sizeof packed[k].r)) {
            memcpy(offset, packed[k].offset, sizeof packed[k].offset);
            data_block(stage, unit, packed[k].t);
            return;
        }
    for (int i = 0; i < 16; i++) {
        const BufferRange *r = &st.storage[stage][i];
        offset[i] = ~0u;
        if (!(which >> i & 1) || !r->address || !r->size) continue;
        n[i] = r->size;
        if (total + n[i] > 1 << 20) { gpu_warn("storage buffers over 1 MiB", n[i] >> 10); n[i] = (1 << 20) - total; if (!n[i]) continue; }
        offset[i] = total;
        total += UP(n[i], 16);
    }
    uint8_t *to;
    const GX2Texture *t = data_texture(total ? total : 16, &to);
    if (!t) return;
    if (!total) memset(to, 0, 16);
    if (first.size) memcpy(to, gptr(first.address), first.size);
    for (int i = 0; i < 16; i++) if (offset[i] != ~0u) memcpy(to + offset[i], gptr(st.storage[stage][i].address), n[i]);
    data_ready(t, total ? total : 16);
    if (packed_n < 32 && keeping()) {
        packed[packed_n].which = which; packed[packed_n].t = t; packed[packed_n].first = first;
        memcpy(packed[packed_n].r, st.storage[stage], sizeof packed[0].r);
        memcpy(packed[packed_n++].offset, offset, sizeof packed[0].offset);
    }
    gpu_time(T_DATA);
    data_block(stage, unit, t);
}

// ZLAU_TEST_FRESH: what is copied anew for every draw, never reused: 1 vertices, 2 constants, 4 lists of corners (add them up)
static int fresh(void) { static int v = -1; if (v < 0) v = getenv("ZLAU_TEST_FRESH") ? atoi(getenv("ZLAU_TEST_FRESH")) : 0; return st.color.blend_enable & 1 ? v : 0; }
static const void *copied(const void *p, uint32_t size) {
    uint8_t *to = gpu_temp(UP(size, 256), 256);
    if (!to) return p;
    memcpy(to, p, size);
    GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER | GX2_INVALIDATE_MODE_UNIFORM_BLOCK), to, UP(size, 256));
    return to;
}
static void constants(Shader *s, int stage, const uint8_t *driver) {
    const uint8_t *map = stage == VERTEX ? s->e->vs_cbuf : s->e->fs_cbuf;
    static uint8_t *zeros;
    if (!zeros) { zeros = gpu_alloc(0x10000, 256); if (!zeros) return; memset(zeros, 0, 0x10000); GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK), zeros, 0x10000); }
    for (uint32_t slot = 0; slot < 17; slot++) {
        if (map[slot] == NOT_USED || (stage == PIXEL && slot >= 3 && map[slot] & IN_TEXTURE && map[slot] == map[17])) continue;       // (the second: storage_texture has it)
        const uint8_t *from = zeros;
        uint32_t size = 0x10000, address = 0, unit = map[slot] & 0x7F;
        if (slot == 0) { from = driver; size = 0x800; }
        else if (slot == 1) {
            address = st.program.code[stage] + g_ld32(st.program.control[stage] + 0x700);
            size = g_ld32(st.program.control[stage] + 0x6FC);
        } else if (slot >= 3) { address = st.uniform[stage][slot - 3].address; size = st.uniform[stage][slot - 3].size; }
        if (without.tables && slot) address = 0;
        if (address && size) from = gptr(address); else if (slot) size = 0x10000;
        if (size > 0x10000) size = 0x10000;
        if (map[slot] & IN_TEXTURE) {
            bool there;
            const void **place = kept_at(address, size, 0, &there);
            const GX2Texture *t = *place;
            if (!there) {
                uint8_t *to;
                t = data_texture(size, &to);
                if (!t) continue;
                memcpy(to, from, size);
                data_ready(t, size);
                *place = t;
            }
            data_block(stage, unit, t);
            continue;
        }
        uint32_t most = stage == VERTEX ? s->vs_block_size[unit & 15] : s->ps_block_size[unit & 15];
        if (most && size > most) size = most;
        if (most > size || (uint32_t)from & 255) {      // the shader could read past its end, or it isn't where the GPU can use it
            uint32_t whole = most > size ? most : UP(size, 256);
            bool there;
            const void **place = kept_at(address, size, whole, &there);
            const uint8_t *copy = *place;
            if (!there) {
                uint8_t *to = gpu_temp(whole, 256);
                memcpy(to, from, size);
                memset(to + size, 0, whole - size);
                GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK), to, whole);
                place = kept_at(address, size, whole, &there);          // (making room may have forgotten all)
                *place = copy = to;
            }
            block(stage, unit, whole, copy);
        } else {
            if (address) gpu_flush(from, UP(size, 256), (GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK));
            if (fresh() & 2 && address) from = copied(from, UP(size, 256));
            block(stage, unit, UP(size, 256), from);
        }
    }
}

static uint32_t cube_levels[PICTURES];                        // of the textures of this draw: 0 if it is no cube map
static Image *read_copy;                                // a texture of this draw is the target of a copy that was put off
static Image *copy_source(Image *h);
static bool clear_useless(const DrawCall *d);
static bool read_new;                                   // something this draw reads was drawn since the chip last put everything into memory
static Image *read_packed;                              // a texture of this draw is a depth that has to be unpacked first
static void textures(const Shader *s) {
    static GX2Texture *none;                            // black, for one that isn't there
    for (uint32_t i = 0; i < PICTURES; i++) {
        uint32_t unit = picture_unit(s->e, i), index = picture_index(s->e, i);
        if (unit == NOT_USED) { cube_levels[i] = 0; continue; }
        uint32_t handle = index < 32 ? st.texture[PIXEL][index] : 0, id = handle & 0xFFFFF, sampler = handle >> 20;
        const GX2Texture *t = NULL;
        cube_levels[i] = 0;
        if (handle && st.textures && st.textures->entries && id < st.textures->count && !(without.textures >> i & 1)) {
            const TexturePoolEntry *e = &((const TexturePoolEntry *)st.textures->entries)[id];
            Image *h = image_find((uint32_t)e->texture, false);
            Image *own = h;
            if (h && !(h = copy_source(h))) { read_copy = own; h = own; }
            if (h) t = image_texture(h, &((const Texture *)gptr(e->texture))->d, &e->view, false);
            if (h) image_check(h);
            if (h && h->target && !h->gpu_wrote && read_copy != h) dark_note("READS EMPTY: %ux%u, format %x, at %08x, pixel shader %08x into %08x", (unsigned)h->desc.width, (unsigned)h->desc.height, (unsigned)h->desc.format, (unsigned)h->address, (unsigned)(st.program.hash[1] >> 32), color ? (unsigned)color->address : 0);
            if (h && h->packed) read_packed = h;
            if (h && image_new(h)) read_new = true;
            if (h && h == own && (h == color || h == depth) && h->shape.levels == 1 && h->surface.depth == 1) gpu_warn("a target is read while it is drawn into, format", h->desc.format);
        }
        if (!t) {
            if (!none) {
                none = calloc(1, sizeof *none);
                none->surface = (GX2Surface){ .dim = GX2_SURFACE_DIM_TEXTURE_2D, .width = 8, .height = 8, .depth = 1, .mipLevels = 1, .format = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                                              .use = GX2_SURFACE_USE_TEXTURE, .tileMode = GX2_TILE_MODE_LINEAR_ALIGNED };
                GX2CalcSurfaceSizeAndAlignment(&none->surface);
                none->surface.image = gpu_alloc(none->surface.imageSize, none->surface.alignment);
                memset(none->surface.image, 0, none->surface.imageSize);
                GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, none->surface.image, none->surface.imageSize);
                none->viewNumMips = none->viewNumSlices = 1;
                none->compMap = SEL_MASK(0, 1, 2, 5);
                GX2InitTextureRegs(none);
            }
            gpu_warn("a texture isn't there, place", index);
            t = none;
        }
        if (t->surface.dim == GX2_SURFACE_DIM_TEXTURE_CUBE) cube_levels[i] = t->viewNumMips;
        GX2SetPixelTexture(t, unit);
        const SamplerDesc *d = st.samplers && st.samplers->entries && sampler < st.samplers->count ? &((const SamplerDesc *)st.samplers->entries)[sampler] : NULL;
        SamplerDesc plain;
        if (d && without.slant && d->max_anisotropy > 1) { plain = *d; plain.max_anisotropy = 1; d = &plain; }
        GX2SetPixelSampler(d ? sampler_find(d) : nearest(), unit);
    }
}

// Does only the sun shine? What the lists of lamps were last filled with (compute, below): if the only lamp that is on is number 0 and shines everywhere, each tile has just that one,
// and most shaders for light are there a second time without everything that has to do with lists (tools/m6/sun.py)
static struct { uint32_t lists, counts, lamps; bool sun; } lit[4];
static uint32_t lit_n;
static void lit_set(uint32_t lists, uint32_t counts, uint32_t lamps) {
    const uint8_t *l = gptr(lamps);
    bool sun = lamps_u32(l) == 0 && lamps_u32(l + 4);
    for (uint32_t i = 1; i < LAMPS && sun; i++) sun = !lamps_u32(l + i * LAMP_BYTES + 4) || lamps_u32(l + i * LAMP_BYTES) > 2;       // (as lamps_sort sees it)
    uint32_t k = 0;
    while (k < 4 && lit[k].lists != lists && lit[k].counts != counts) k++;
    if (k == 4) k = lit_n++ % 4;
    lit[k].lists = lists; lit[k].counts = counts; lit[k].lamps = lamps; lit[k].sun = sun;
}
// ZLAU_TILES=1 (the standard; 0: the game's own lists): lamps that surely don't reach a tile are taken out of its list (lamps_trim). 2: as 1, and in the frames of ZLAU_PASSES that are drawn draw by draw each
// draw that reads the lists is made with the game's lists as well and compared (console only)
static struct { uint32_t lists, counts, tiles, taken, pictures; OSTime time; uint8_t *full; } trim;
static int trimming(void) { static int v = -1; if (v < 0) v = getenv("ZLAU_TILES") ? atoi(getenv("ZLAU_TILES")) : 1; return v; }
static void trim_lists(const uint8_t *view, const uint8_t *lamps, uint32_t size, const uint32_t groups[3], uint32_t lists, uint32_t counts) {
    uint32_t tiles = groups[0] * groups[1];
    trim.lists = lists; trim.counts = counts; trim.tiles = 0;
    if (trimming() == 2 && tiles <= 1024) {
        if (!trim.full) trim.full = malloc(1024 * (LAMPS_PER_TILE + 1) * 4);
        if (trim.full) { memcpy(trim.full, gptr(lists), tiles * LAMPS_PER_TILE * 4); memcpy(trim.full + tiles * LAMPS_PER_TILE * 4, gptr(counts), tiles * 4); trim.tiles = tiles; }
    }
    OSTime from = OSGetTime();
    trim.taken += lamps_trim(view, lamps, size, groups[0], groups[1], gptr(lists), gptr(counts));
    trim.time += OSGetTime() - from;
    if (++trim.pictures == 300) {
        printf("lamps: %u taken out of the tiles' lists in 300 pictures, %u us a picture\n", (unsigned)trim.taken, (unsigned)(OSTicksToMicroseconds(trim.time) / 300));
        trim.taken = trim.pictures = 0; trim.time = 0;
    }
}
static void trim_swap(void) {                           // the game's lists in, ours out, or back
    uint8_t *a = gptr(trim.lists), *b = gptr(trim.counts), *f = trim.full;
    for (uint32_t i = 0; i < trim.tiles * LAMPS_PER_TILE * 4; i++, f++) { uint8_t t = a[i]; a[i] = *f; *f = t; }
    for (uint32_t i = 0; i < trim.tiles * 4; i++, f++) { uint8_t t = b[i]; b[i] = *f; *f = t; }
    packed_n = 0;
}
static Shader *shader_now(void) {                       // for the next draw
    Shader *s = shader_find(st.program.hash[0], st.program.hash[1]);
    if (!s || s->e->sun == ~0u) return s;
    const BufferRange *b = st.storage[PIXEL], *u = &st.uniform[PIXEL][s->e->sun_lamps - 3];
    for (int k = 0; k < 4; k++)
        if (lit[k].sun && b[0].address == lit[k].lists && b[1].address == lit[k].counts && u->address == lit[k].lamps && u->size >= LAMP_BYTES && !lamps_u32(gptr(u->address))) return shader_sun(s);
    return s;
}

// Everything the two shaders read except vertices
static void resources(Shader *s) {
    const PakEntry *e = s->e;
    uint32_t at[2][16];
    memset(at, 0xFF, sizeof at);
    if (e->vs_storage != NOT_USED) {
        if (e->vs_storage & IN_TEXTURE) storage_texture(VERTEX, e->vs_storage & 0x7F, e->vs_storage_read ? e->vs_storage_read : 0xFFFF, (BufferRange){ 0 }, at[VERTEX]);
        else gpu_warn("vertex storage of another kind", e->vs_storage);
    }
    if (e->fs_cbuf[17] != NOT_USED) {
        if (e->fs_cbuf[17] & IN_TEXTURE) {
            BufferRange first = { 0 };
            for (int k = 3; k < 17; k++) if (e->fs_cbuf[k] == e->fs_cbuf[17]) first = st.uniform[PIXEL][k - 3];
            storage_texture(PIXEL, e->fs_cbuf[17] & 0x7F, 0xFFFF, first, at[PIXEL]);
        }
        else {                                          // the first 512 bytes of each
            uint32_t unit = e->fs_cbuf[17], size = s->ps_block_size[unit & 15] ? s->ps_block_size[unit & 15] : 0x2000;
            uint8_t *p = gpu_temp(size, 256);
            memset(p, 0, size);
            for (uint32_t i = 0; i < 16 && i * 512 < size; i++) {
                const BufferRange *r = &st.storage[PIXEL][i];
                uint32_t n = r->size < 512 ? r->size : 512;
                if (n > size - i * 512) n = size - i * 512;
                if (r->address) memcpy(p + i * 512, gptr(r->address), n);
            }
            GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK), p, size);
            GX2SetPixelUniformBlock(unit, size, p);
        }
    }
    uint8_t *driver = NULL;
    if (e->vs_cbuf[0] != NOT_USED || e->fs_cbuf[0] != NOT_USED) {       // the driver's constants: where the storage buffers are
        uint32_t sizes[2][16];
        for (int k = 0; k < 2; k++) for (int i = 0; i < 16; i++) sizes[k][i] = at[k][i] == ~0u ? 0 : st.storage[k][i].size;
        if (driver_last.p && keeping() && !memcmp(driver_last.at, at, sizeof at) && !memcmp(driver_last.size, sizes, sizeof sizes)) driver = driver_last.p;
        else {
            driver = gpu_temp(0x800, 256);
            memset(driver, 0, 0x800);
            for (int k = 0; k < 2; k++)
                for (int i = 0; i < 16; i++) {
                    if (at[k][i] == ~0u) continue;
                    uint8_t *p = driver + 0x110 + 0x400 * k + 16 * i;
                    w32(p, at[k][i]); w32(p + 4, 1); w32(p + 8, sizes[k][i]);
                }
            GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK), driver, 0x800);
            memcpy(driver_last.at, at, sizeof at); memcpy(driver_last.size, sizes, sizeof sizes); driver_last.p = driver;
        }
    }
    constants(s, VERTEX, driver);
    constants(s, PIXEL, driver);
    gpu_time(T_BLOCKS);
    textures(s);
    if (e->fs_scale != NOT_USED || e->vs_scale1) {      // 0 to 16: for drawing at another size, not used. From 32: how many levels the cube maps have
        enum { ALL = 65 * 16 };
        static uint8_t *one;
        if (!one && (one = gpu_alloc(ALL, 256))) {
            for (int i = 0; i < ALL / 4; i++) w32(one + 4 * i, i == 2 || i == 3 ? 0 : 0x3F800000);
            GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK), one, ALL);
        }
        uint8_t *p = one;
        if (e->fs_scale != NOT_USED)
            for (uint32_t i = 0; i < PICTURES; i++) {
                if (cube_levels[i] < 2) continue;
                if (p == one) { p = gpu_temp(ALL, 256); memcpy(p, one, ALL); }
                w32(p + (32 + i) * 16, bits((float)cube_levels[i]));
            }
        if (p != one) GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK), p, ALL);
        if (e->fs_scale != NOT_USED) GX2SetPixelUniformBlock(e->fs_scale, ALL, p);
        if (e->vs_scale1) GX2SetVertexUniformBlock(e->vs_scale1 - 1u, ALL, one);
    }
    gpu_time(T_TEXTURES);
}

// ---- vertices

// Cemu only: a copy of a vertex buffer in which some values have the other byte order
static const void *swapped(const uint8_t *from, uint32_t size, uint32_t stride, const Fetch *f, uint32_t stream) {
    static struct { const uint8_t *from; uint32_t size, stride, hash, frame, fields; uint8_t *copy; } all[2048];
    uint32_t fields = stride * 31, h;
    for (uint32_t i = 0; i < f->nswap; i++) if (f->swap[i].stream == stream) fields = fields * 31 + f->swap[i].offset * 8 + f->swap[i].swap;
    h = ((uint32_t)from >> 4 ^ fields ^ size) % 2048;
    for (int k = 0; k < 64; k++, h = (h + 1) % 2048) if (!all[h].from || (all[h].from == from && all[h].size == size && all[h].fields == fields)) break;
    if (all[h].copy && all[h].from == from && all[h].size == size && all[h].fields == fields && all[h].frame == gpu_frame) return all[h].copy;
    uint32_t hash = 1;
    for (uint32_t i = 0; i + 4 <= size; i += 4) hash = (hash ^ *(const uint32_t *)(from + i)) * 16777619u + (hash >> 15);
    if (all[h].copy && all[h].from == from && all[h].size == size && all[h].fields == fields && all[h].hash == hash) { all[h].frame = gpu_frame; return all[h].copy; }
    GX2DrawDone();
    if (all[h].copy && all[h].size != size) { free(all[h].copy); all[h].copy = NULL; }
    if (!all[h].copy && !(all[h].copy = gpu_alloc(size, 64))) { all[h].from = NULL; gpu_warn("no memory for vertices, KiB", size >> 10); return from; }
    all[h].from = from; all[h].size = size; all[h].fields = fields; all[h].hash = hash; all[h].frame = gpu_frame;
    uint8_t *to = all[h].copy;
    memcpy(to, from, size);
    for (uint32_t i = 0; i < f->nswap; i++) {
        const SwapField *w = &f->swap[i];
        if (w->stream != stream) continue;
        for (uint32_t at = w->offset; at + w->size <= size; at += stride) {
            for (uint32_t k = 0; k < w->size; k += w->swap)
                for (uint32_t b = 0; b < w->swap; b++) to[at + k + b] = from[at + k + w->swap - 1 - b];
            if (!stride) break;
        }
    }
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, to, size);
    return to;
}

static const uint32_t *vertex_at[16];                    // (for trace_vertices)
static void vertices(const Fetch *f, uint32_t base_instance) {
    for (uint32_t i = 0; i < 16; i++) {
        if (!(f->streams >> i & 1)) continue;
        const BufferRange *r = &st.vertex[i];
        if (!r->address || !r->size) { gpu_warn("a vertex buffer isn't there, place", i); continue; }
        const void *p = gptr(r->address);
        bool swap = false;
        for (uint32_t k = 0; k < f->nswap; k++) swap |= f->swap[k].stream == i;
        if (swap) p = swapped(p, r->size, st.stream[i].stride, f, i);
        else gpu_flush(p, r->size, GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER);
        if (fresh() & 1) p = copied(p, r->size);
        vertex_at[i] = p;
        // What advances once per thing starts at the thing that is drawn first, instead of telling the GPU its number (GX2DrawIndexedEx2, GX2DrawEx2):
        // Cemu 2.6 then takes the list of corners for one of another kind, and has nothing for draws without a list.
        uint32_t skip = st.stream[i].divisor ? base_instance * st.stream[i].stride : 0;
        if (skip >= r->size) { gpu_warn("a first instance past the end of its buffer", base_instance); skip = 0; }
        GX2SetAttribBuffer(i, r->size - skip, st.stream[i].stride, (const uint8_t *)p + skip);
    }
}

static uint32_t draws, skipped, no_shader;
// Our depth has no stencil (see format_of in textures_wiiu.c), and so far it isn't missed: the game marks its characters with 1 but only ever looks for 2,
// which nothing writes. So this keeps track of the bits that were ever written. What a draw finds in the others is certain: 0. If it looks at one that
// was written, the log says so: then there has to be a real stencil.
static uint32_t stencil_written;
static bool stencil_lets(void) {                        // is there anything to draw?
    const DepthStencilState *s = &st.ds;
    if (!s->stencil_test) return true;
    int passes = -1;
    for (int f = 0; f < 2; f++) {
        if (st.polygon.cull_face >> f & 1) continue;
        uint32_t look = st.stencil_value_mask[f] & 255, ref = st.stencil_ref[f] & look, func = s->stencil_func[f];     // (is ref less than, ... what is there?)
        bool pass = func == 8 || func == 7 || (func == 3 || func == 4 ? ref == 0 : func == 5 || func == 6 ? ref != 0 : false);
        if (func != 1 && func != 8 && look & stencil_written) gpu_warn("a draw looks at a stencil that was written: pixel shader", (uint32_t)(st.program.hash[1] >> 32));
        if (passes >= 0 && passes != pass) gpu_warn("a stencil differs for front and back: pixel shader", (uint32_t)(st.program.hash[1] >> 32));
        passes = passes < 0 ? pass : passes | pass;
        for (int k = 0; k < 12; k += 4) {
            uint32_t op = s->stencil_ops[f] >> k & 15, new = op == 3 ? st.stencil_ref[f] : op > 3 ? 255 : 0;
            if (new & st.stencil_mask[f] & 255 & ~stencil_written) {
                stencil_written |= new & st.stencil_mask[f] & 255;
                gpu_warn("stencil bits written so far", stencil_written);
            }
        }
    }
    return passes != 0;
}

static void draw(const DrawCall *d) {
    static const uint8_t modes[7] = { GX2_PRIMITIVE_MODE_POINTS, GX2_PRIMITIVE_MODE_LINES, GX2_PRIMITIVE_MODE_LINE_LOOP, GX2_PRIMITIVE_MODE_LINE_STRIP,
                                      GX2_PRIMITIVE_MODE_TRIANGLES, GX2_PRIMITIVE_MODE_TRIANGLE_STRIP, GX2_PRIMITIVE_MODE_TRIANGLE_FAN };
    draws++;
    if (d->mode > 6 || !d->count || !d->instances) { if (d->mode > 6) gpu_warn("a shape that isn't done yet", d->mode); skipped++; return; }
    Shader *s = shader_now();
    if (!s) {
        no_shader++;
        gpu_warn("no converted shaders for vertex", (uint32_t)(st.program.hash[0] >> 32));
        gpu_warn("                        and pixel", (uint32_t)(st.program.hash[1] >> 32));
        return;
    }
    const Fetch *f = fetch_find(st.attrib, st.nattribs, st.stream, s->e->vs_attribs);
again:
    read_packed = read_copy = NULL;
    read_new = false;
    if (!f || !set_targets()) { skipped++; return; }
    if (depth && !stencil_lets()) { gpu_warn("not drawn, because of the stencil: pixel shader", (uint32_t)(st.program.hash[1] >> 32)); return; }
    if (color && clear_useless(d)) goto again;
    bool lost = color && copy_rewrites(color, false);
    if (depth && st.ds.depth_test) lost |= st.ds.depth_write ? copy_rewrites(depth, false) : copy_wanted(depth);
    if (lost) goto again;
    if (depth && st.ds.depth_test && image_check(depth)) goto again;
    // What was drawn before is put into memory before something reads it, and when the targets change (set_targets). Before every draw it would be safe too,
    // but the chip then finishes each draw before it begins the next, and reads its textures anew. ZLAU_FLUSH=1: every time
    if (flush_always < 0) flush_always = getenv("ZLAU_FLUSH") && atoi(getenv("ZLAU_FLUSH"));
    if (flush_always) image_flush();
    set_state();
    GX2SetFetchShader(&f->fetch);
    gpu_share(s->vs->regs.sq_pgm_resources_vs & 0xFF, s->ps->regs.sq_pgm_resources_ps & 0xFF);
    GX2SetVertexShader(s->vs);
    GX2SetPixelShader(s->ps);
    gpu_time(T_DRAW);
    vertices(f, d->base_instance);
    gpu_time(T_VERTICES);
    resources(s);
    if (read_copy) { copy_wanted(read_copy); goto again; }
    if (read_packed) { image_unpack(read_packed); goto again; }      // (it also takes back everything set for this draw)
    if (read_new) image_flush();
    GX2PrimitiveMode mode = (GX2PrimitiveMode)modes[d->mode];
    if (d->index_type > 2) GX2DrawEx(mode, d->count, d->first, d->instances);
    else {
        const uint8_t *from = gptr(d->indices);
        const void *p = from;
        GX2IndexType type = d->index_type == 2 ? GX2_INDEX_TYPE_U32_LE : GX2_INDEX_TYPE_U16_LE;
        if (d->index_type == 0) {                       // single bytes: the GPU has no such kind
            uint16_t *w = gpu_temp(UP(d->count * 2, 32), 32);
            for (uint32_t i = 0; i < d->count; i++) w[i] = from[i];
            type = GX2_INDEX_TYPE_U16;
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, w, d->count * 2);
            p = w;
        } else if (d->index_type == 2 && !gpu_console) {    // Cemu doesn't know this kind the way the game has it (nothing is drawn, or it stops)
            uint32_t *w = gpu_temp(UP(d->count * 4, 32), 32);
            for (uint32_t i = 0; i < d->count; i++) w[i] = __builtin_bswap32(((const uint32_t *)from)[i]);
            type = GX2_INDEX_TYPE_U32;
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, w, d->count * 4);
            p = w;
        } else gpu_flush(p, d->count * (d->index_type == 2 ? 4 : 2), GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER);
        if (fresh() & 4) p = copied(p, d->count * (d->index_type == 2 ? 4 : 2));
        GX2DrawIndexedEx(mode, d->count, type, p, d->base_vertex, d->instances);
    }
    if (color) { image_written(color); color->draws++; }
    if (depth && st.ds.depth_test && st.ds.depth_write) { image_written(depth); depth->draws++; }    // (one that is only asked, like the texts' and symbols', does well in slow memory)
}

// ---- pictures onto pictures

static bool over;
void draw_over(const GX2Texture *t, const float uv[4], const float to[4]) {
    over = true;
    draw_picture(&shader_show, t, uv, to, false);
    over = false;
}
static float edge[2];                                    // the size of what is drawn into, if the picture can be bigger than that. The chip doesn't stop there by itself: it writes on into other memory
void draw_picture(Shader *s, const GX2Texture *t, const float uv[4], const float to[4], bool linear) {
    float *v = gpu_temp(64, 64);
    const float all[16] = { -1, 1, uv[0], uv[1], 1, 1, uv[2], uv[1], -1, -1, uv[0], uv[3], 1, -1, uv[2], uv[3] };
    memcpy(v, all, 64);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, v, 64);
    bool d = s == &shader_show_depth;
    GX2SetTargetChannelMasks(d ? (GX2ChannelMask)0 : GX2_CHANNEL_MASK_RGBA, 0, 0, 0, 0, 0, 0, 0);
    GX2SetColorControl(GX2_LOGIC_OP_COPY, over ? 1 : 0, FALSE, !d);
    if (over) GX2SetBlendControl(GX2_RENDER_TARGET_0, GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_INV_SRC_ALPHA, GX2_BLEND_COMBINE_MODE_ADD,
                                 TRUE, GX2_BLEND_MODE_ONE, GX2_BLEND_MODE_INV_SRC_ALPHA, GX2_BLEND_COMBINE_MODE_ADD);
    GX2SetDepthOnlyControl(d, d, GX2_COMPARE_FUNC_ALWAYS);
    GX2SetPolygonControl(GX2_FRONT_FACE_CCW, FALSE, FALSE, FALSE, GX2_POLYGON_MODE_TRIANGLE, GX2_POLYGON_MODE_TRIANGLE, FALSE, FALSE, FALSE);
    GX2ViewportReg r;
    GX2InitViewportReg(&r, to[0], to[1], to[2], to[3], 0, 1);
    r.pa_cl_vport_zscale = bits(1);
    r.pa_cl_vport_zoffset = 0;
    GX2SetViewportReg(&r);
    float right = to[0] + to[2], below = to[1] + to[3];
    if (edge[0] > 0 && right > edge[0]) right = edge[0];
    if (edge[1] > 0 && below > edge[1]) below = edge[1];
    GX2SetScissor((uint32_t)to[0], (uint32_t)to[1], (uint32_t)(right > to[0] ? right - to[0] : 0), (uint32_t)(below > to[1] ? below - to[1] : 0));
    static const SamplerDesc smooth = { .min_filter = 1, .mag_filter = 1 };
    gpu_share(s->vs->regs.sq_pgm_resources_vs & 0xFF, s->ps->regs.sq_pgm_resources_ps & 0xFF);
    GX2SetFetchShader(fetch_show());
    GX2SetVertexShader(s->vs);
    GX2SetPixelShader(s->ps);
    GX2SetAttribBuffer(0, 64, 16, v);
    GX2SetPixelTexture(t, 0);
    GX2SetPixelSampler(linear ? sampler_find(&smooth) : nearest(), 0);
    GX2DrawEx(GX2_PRIMITIVE_MODE_TRIANGLE_STRIP, 4, 0, 1);
    draw_reset();
}

// (told: how the game describes the first one. The game's own record isn't looked at here: it may be about something else by now)
static void copy_now(Image *a, Image *b, const TexDesc *told_a, const ImageRef *from, const ImageRef *to, uint32_t flags) {
    if (a->depth != b->depth) { gpu_warn("copy between depth and color, formats", a->desc.format << 8 | b->desc.format); return; }
    uint32_t la, lb, ka, kb;
    image_level(a, &from->p.view, &la, &ka);
    image_level(b, &to->p.view, &lb, &kb);
    if (a->target && !a->gpu_wrote) dark_note("COPIES EMPTY: %ux%u, format %x, at %08x to %08x", (unsigned)a->desc.width, (unsigned)a->desc.height, (unsigned)a->desc.format, (unsigned)a->address, (unsigned)b->address);
    image_check(a);
    image_unpack(a);
    if (ka || kb || from->size[2] > 1) gpu_warn("copy of a layer", ka << 16 | kb << 8 | (uint32_t)from->size[2]);
    float aw = (float)(a->shape.width >> la ? a->shape.width >> la : 1), ah = (float)(a->shape.height >> la ? a->shape.height >> la : 1);
    float bw = (float)(b->shape.width >> lb ? b->shape.width >> lb : 1), bh = (float)(b->shape.height >> lb ? b->shape.height >> lb : 1);
#define SIZE(r, i, all) ((r)->size[i] > 0 ? (float)(r)->size[i] : (all) - (float)(r)->at[i])
    float uv[4] = { (float)from->at[0] / aw, (float)from->at[1] / ah, ((float)from->at[0] + SIZE(from, 0, aw)) / aw, ((float)from->at[1] + SIZE(from, 1, ah)) / ah };
    float box[4] = { (float)to->at[0], (float)to->at[1], SIZE(to, 0, bw), SIZE(to, 1, bh) };
    // Without smoothing, half the size reads exactly on the border of two pixels: chance would decide. The later one, as in ZLAA (the shadows in corners depend on it)
    if ((b->depth || !(flags & 1)) && (box[2] != SIZE(from, 0, aw) || box[3] != SIZE(from, 1, ah)))
        for (int i = 0; i < 4; i++) uv[i] += 0.0625f / (i & 1 ? ah : aw);
    TextureView v = from->p.view;                       // one level, as it is
    v.set = (v.set & ~(uint32_t)VIEW_SWIZZLE) | VIEW_LEVELS;
    v.base_level = (uint16_t)la;
    v.num_levels = 1;
    const GX2Texture *t = image_texture(a, told_a, &v, false);
    if (!t) return;
    image_flush();
    if (box[0] + box[2] > bw || box[1] + box[3] > bh) {     // (when the game changes the size it draws at)
        static int told;
        if (told++ < 40) printf("draw: a copy goes over the edge: picture %u, from %ux%u (%d %d, %d %d) at %08x to %ux%u (%d %d, %d %d) at %08x, depth %d\n", (unsigned)gpu_frame, (unsigned)aw, (unsigned)ah, (int)from->at[0],
                                (int)from->at[1], (int)from->size[0], (int)from->size[1], (unsigned)a->address, (unsigned)bw, (unsigned)bh, (int)to->at[0], (int)to->at[1], (int)to->size[0], (int)to->size[1], (unsigned)b->address, b->depth);
    }
    if (b->depth) {
        GX2DepthBuffer d;
        if (!image_depth(b, &to->p.view, &d)) return;
        GX2SetDepthBuffer(&d);
        edge[0] = bw; edge[1] = bh;
        draw_picture(&shader_show_depth, t, uv, box, false);
    } else {
        GX2ColorBuffer d;
        if (!image_color(b, &to->p.view, &d)) return;
        GX2SetColorBuffer(&d, GX2_RENDER_TARGET_0);
        edge[0] = bw; edge[1] = bh;
        draw_picture(&shader_show, t, uv, box, flags & 1);
    }
    edge[0] = edge[1] = 0;
    image_written(b);
}

// ---- copies that can wait
// The game copies whole pictures it may not need: one is cleared right after, one is only read where there is water, one is read while what it was copied from
// is still the same. So a copy of a whole picture into another of the same size waits until something reads it (then it is made, or the shader gets
// the picture it comes from), or until that picture is about to change (then it is made first), or until it is overwritten (then it is never made).
// The one thing that isn't certain: the picture it comes from changes in a LATER frame, and nothing has read the copy. It is made then too, until three such copies in
// a row were overwritten unread (good); from then on it is left out (stale). If one is read after all, the log says so and it is always made from then on (late).
// ZLAU_LATE_COPIES=0: every copy at once. 1: all of this. 2: shaders never get the picture it comes from.
static struct Later { Image *a, *b; TexDesc told; ImageRef from, to; uint32_t flags, frame; } later[8];
static int nlater;
static struct { uint32_t put_off, made, straight, left_out, never; } copies;
static int late_copies(void) { static int on = -1; if (on < 0) on = getenv("ZLAU_LATE_COPIES") ? atoi(getenv("ZLAU_LATE_COPIES")) : 1; return on; }
static struct Later copy_take(int i) { struct Later l = later[i]; memmove(&later[i], &later[i + 1], (size_t)(--nlater - i) * sizeof l); return l; }

// ---- clears that can wait
// The game clears its finished picture at the start of each frame, and the last big step then paints all of it (0.23 ms for nothing). So a clear of a whole picture
// waits, too, until something reads the picture or draws into it, and is left out if that draw covers every pixel. ZLAU_LATE_CLEARS=0: every clear at once.
// 2: to prove that: where a clear would be left out, the picture is made pink instead. Nobody may ever see any of it.
static struct Cleared { Image *h; PictureRef p; float f[4]; } cleared[4];
static int ncleared;
static struct { uint32_t put_off, made, never, covered; } clears;          // never: made again or copied over; covered: painted over
static int late_clears(void) { static int on = -1; if (on < 0) on = getenv("ZLAU_LATE_CLEARS") ? atoi(getenv("ZLAU_LATE_CLEARS")) : 1; return on; }
// The whole picture as it is: the game's views often say once more what the picture is anyway
static bool view_whole(const TextureView *v, const Image *h) {
    return h->target && h->shape.levels == 1 && h->shape.layers == 1 && h->surface.depth == 1 && !(v->set & VIEW_SWIZZLE) && (!(v->set & VIEW_FORMAT) || v->format == h->desc.format)
        && (!(v->set & VIEW_TARGET) || v->target == h->desc.target) && (!(v->set & VIEW_LEVELS) || !v->base_level) && (!(v->set & VIEW_LAYERS) || !v->min_layer);
}
static bool clear_now(const struct Cleared *c, bool pink) {
    GX2ColorBuffer b;
    if (!image_color(c->h, &c->p.view, &b)) return false;
    if (pink) GX2ClearColor(&b, 1, 0, 1, 1); else GX2ClearColor(&b, c->f[0], c->f[1], c->f[2], c->f[3]);
    gpu_state();
    image_written(c->h);
    return true;
}
static struct Cleared clear_take(int i) { struct Cleared c = cleared[i]; memmove(&cleared[i], &cleared[i + 1], (size_t)(--ncleared - i) * sizeof c); return c; }
static bool clear_wanted(const Image *h) {
    for (int i = 0; i < ncleared; i++) if (cleared[i].h == h) { struct Cleared c = clear_take(i); clears.made++; return clear_now(&c, false); }
    return false;
}
static void clear_never(const Image *h) { for (int i = 0; i < ncleared; i++) if (cleared[i].h == h) { clear_take(i--); clears.never++; } }
// Does this draw paint every pixel of the target? Only said of what is known for sure: vertex shader 9282855c puts each corner where the game's data says (its first
// input, x and y), pixel shader 73b0377d gives every pixel a color; two triangles that make up the whole, nothing cut off, mixed or masked.
static bool draw_covers(const DrawCall *d) {
    if ((uint32_t)(st.program.hash[0] >> 32) != 0x9282855c || (uint32_t)(st.program.hash[1] >> 32) != 0x73b0377d || d->mode != 4 || d->count != 6 || d->instances != 1) return false;
    if (st.color.blend_enable & 1 || (st.color.logic_op && st.color.logic_op != 3) || (st.color.alpha_test && st.color.alpha_test != 8) || (st.channel_mask & 15) != 15) return false;
    if ((depth && (st.ds.depth_test || st.ds.stencil_test)) || (st.polygon.cull_face && st.polygon.cull_face != 2) || (st.polygon.polygon_mode && st.polygon.polygon_mode != 2) || st.restart) return false;
    if (width != color->shape.width || height != color->shape.height || !view_whole(&st.targets.color[0].view, color)) return false;
    if (st.viewport[0] != 0 || st.viewport[1] != 0 || st.viewport[2] != (float)width || st.viewport[3] != (float)height) return false;
    if (st.scissor[0] > 0 || st.scissor[1] > 0 || st.scissor[0] + st.scissor[2] < (int32_t)width || st.scissor[1] + st.scissor[3] < (int32_t)height) return false;
    if (!st.nattribs) return false;
    const VertexAttribState *a = &st.attrib[0];
    const BufferRange *v = &st.vertex[a->stream & 15];
    const uint32_t stride = st.stream[a->stream & 15].stride;
    if (!v->address || st.stream[a->stream & 15].divisor) return false;
    uint32_t left[2];                                   // the corner that each triangle doesn't have
    for (uint32_t t = 0; t < 2; t++) {
        uint32_t has = 0;
        float c[3][2];
        for (uint32_t k = 0; k < 3; k++) {
            uint32_t i = t * 3 + k;
            if (d->index_type > 2) i += d->first;
            else {
                const uint8_t *from = gptr(d->indices);
                i = d->index_type == 0 ? from[i] : d->index_type == 1 ? (uint32_t)(from[2 * i] | from[2 * i + 1] << 8) : __builtin_bswap32(((const uint32_t *)from)[i]);
                i += (uint32_t)d->base_vertex;
            }
            uint32_t at = a->offset + i * stride;
            if (at + 8 > v->size) return false;
            uint32_t x = g_ld32(v->address + at), y = g_ld32(v->address + at + 4);
            if ((x & 0x7FFFFFFF) != 0x3F800000 || (y & 0x7FFFFFFF) != 0x3F800000) return false;       // 1 or -1, as a float
            has |= 1u << (x >> 31 | y >> 31 << 1);
            c[k][0] = x >> 31 ? -1 : 1; c[k][1] = y >> 31 ? -1 : 1;
        }
        // Back sides aren't drawn: this one has to go round the way the game calls the front (1: against the clock). (The pink test shows whether that is the right way round)
        bool against = (c[1][0] - c[0][0]) * (c[2][1] - c[0][1]) - (c[2][0] - c[0][0]) * (c[1][1] - c[0][1]) > 0;
        if (st.polygon.cull_face && against != (st.polygon.front_face == 1)) return false;
        uint32_t not = ~has & 15;
        if (!not || not & (not - 1)) return false;
        left[t] = (uint32_t)__builtin_ctz(not);
    }
    return (left[0] ^ left[1]) == 3;                    // opposite corners: the two make up the whole
}
static bool clear_useless(const DrawCall *d) {          // true: the GPU's settings are lost
    int i = 0;
    while (i < ncleared && cleared[i].h != color) i++;
    if (i == ncleared) return false;
    bool covers = draw_covers(d);
    static uint32_t told;
    if (!covers && (uint32_t)(st.program.hash[1] >> 32) == 0x73b0377d && told++ < 3) {
        const VertexAttribState *a = &st.attrib[0];
        const uint32_t at = (uint32_t)st.vertex[a->stream & 15].address + a->offset;
        printf("draw: the last step doesn't cover the picture for sure: mode %u, %u corners, index %u, blend %u, mask %x, depth %d %d, cull %u front %u, view %g %g %g %g, cut %d %d %d %d, target %ux%u, first corner (kind %x) %08x %08x\n",
               (unsigned)d->mode, (unsigned)d->count, (unsigned)d->index_type, st.color.blend_enable, (unsigned)st.channel_mask, depth != NULL, st.ds.depth_test, st.polygon.cull_face, st.polygon.front_face, (double)st.viewport[0], (double)st.viewport[1],
               (double)st.viewport[2], (double)st.viewport[3], (int)st.scissor[0], (int)st.scissor[1], (int)st.scissor[2], (int)st.scissor[3], (unsigned)width, (unsigned)height, (unsigned)a->format, (unsigned)g_ld32(at), (unsigned)g_ld32(at + 4));
    }
    if (!covers) return false;
    struct Cleared c = clear_take(i);
    clears.covered++;
    return late_clears() == 2 && clear_now(&c, true);
}

bool copy_wanted(Image *h) {
    if (clear_wanted(h)) return true;
    if (h->stale) gpu_warn("a copy that was left out is read after all, format", h->desc.format);
    if (h->stale) dark_note("READS OLD: a copy that was left out: %ux%u, format %x, at %08x, pixel shader %08x", (unsigned)h->desc.width, (unsigned)h->desc.height, (unsigned)h->desc.format, (unsigned)h->address, (unsigned)(st.program.hash[1] >> 32));
    if (h->stale || h->old) h->late = true;
    h->stale = h->old = false;
    for (int i = 0; i < nlater; i++)
        if (later[i].b == h) { struct Later l = copy_take(i); copies.made++; copy_now(l.a, l.b, &l.told, &l.from, &l.to, l.flags); return true; }
    return false;
}
bool copy_rewrites(Image *h, bool whole) {
    bool drew = image_take(h);
    if (whole) {
        for (int i = 0; i < nlater; i++) if (later[i].b == h) { copy_take(i--); copies.never++; }
        if (h->old || h->stale) { if (h->good < 3) h->good++; }
        h->old = h->stale = false;
        clear_never(h);
    } else drew |= copy_wanted(h);
    for (int i = 0; i < nlater; i++) {
        if (later[i].a != h) continue;
        struct Later l = copy_take(i);
        bool over = l.frame != gpu_frame;
        if (over && l.b->good >= 3 && !l.b->late) { l.b->stale = true; copies.left_out++; }
        else { copies.made++; copy_now(l.a, l.b, &l.told, &l.from, &l.to, l.flags); l.b->old = over; drew = true; }
        i = -1;
    }
    return drew;
}
void copy_gone(const Image *h) {
    clear_never(h);
    for (int i = 0; i < nlater; i++) {
        if (later[i].a != h && later[i].b != h) continue;
        struct Later l = copy_take(i--);
        if (l.a == h) l.b->stale = true;
    }
}
// What a shader is to read for h: h itself, the picture that a put off copy into it comes from, or NULL: the copy has to be made
static Image *copy_source(Image *h) {
    for (int i = 0; i < ncleared; i++) if (cleared[i].h == h) return NULL;
    for (int i = 0; i < nlater; i++) {
        Image *a = later[i].a;
        if (later[i].b != h) continue;
        static const uint8_t plain[4] = { 2, 3, 4, 5 };
        if (late_copies() == 2 || a->desc.format != h->desc.format || a == color || memcmp(later[i].told.swizzle, plain, 4)) return NULL;
        copies.straight++;
        return a;
    }
    if (h->stale || h->old) copy_wanted(h);             // (nothing to make: only for the log)
    return h;
}
static bool copy_whole(const ImageRef *r, const Image *h) {
    return h->target && h->shape.levels == 1 && h->shape.layers == 1 && h->surface.depth == 1 && !(r->p.view.set & (VIEW_FORMAT | VIEW_SWIZZLE | VIEW_TARGET)) && !r->at[0] && !r->at[1] && !r->at[2]
        && (r->size[0] <= 0 || r->size[0] == (int32_t)h->desc.width) && (r->size[1] <= 0 || r->size[1] == (int32_t)h->desc.height) && r->size[2] <= 1;
}
// The last step of each picture: into a part of the window's, as large as the picture itself. It can go on the screen from where it is
static bool copy_window(const ImageRef *to, const Image *a, const Image *b) {
    return b->shown && !b->depth && !a->depth && b->shape.levels == 1 && b->surface.depth == 1 && !(to->p.view.set & (VIEW_FORMAT | VIEW_SWIZZLE | VIEW_TARGET)) && to->at[0] >= 0 && to->at[1] >= 0 && !to->at[2]
        && to->size[0] == (int32_t)a->desc.width && to->size[1] == (int32_t)a->desc.height && to->size[2] <= 1
        && to->at[0] + to->size[0] <= (int32_t)b->desc.width && to->at[1] + to->size[1] <= (int32_t)b->desc.height;
}
const GX2Texture *copy_shown(Image *h, const int32_t at[4]) {
    for (int i = 0; i < nlater; i++) {
        const struct Later *l = &later[i];
        if (l->b != h || l->to.at[0] != at[0] || l->to.at[1] != at[1] || (int32_t)l->a->desc.width != at[2] || (int32_t)l->a->desc.height != at[3]) continue;
        if (late_copies() == 2 || image_check(l->a)) return NULL;
        TextureView v = l->from.p.view;                 // (as in copy_now)
        v.set = (v.set & ~(uint32_t)VIEW_SWIZZLE) | VIEW_LEVELS;
        v.base_level = 0;
        v.num_levels = 1;
        copies.straight++;
        return image_texture(l->a, &l->told, &v, false);
    }
    return NULL;
}
static void copy(const ImageRef *from, const ImageRef *to, uint32_t flags) {
    Image *a = image_find(from->p.texture, false), *b = image_find(to->p.texture, true);
    if (!a || !b) return;
    const TexDesc told = ((const Texture *)gptr(from->p.texture))->d;
    b->copied = true;
    image_part(b);
    if (!late_copies() || a == b) { copy_now(a, b, &told, from, to, flags); return; }
    copy_wanted(a);
    bool window = copy_whole(from, a) && copy_window(to, a, b);
    const int32_t part[4] = { to->at[0], to->at[1], to->size[0], to->size[1] };
    copy_rewrites(b, copy_whole(to, b) || (window && !memcmp(b->part, part, sizeof part)));    // (what lies around that part is never seen)
    memcpy(b->part, part, sizeof part);
    if (!window && (a->depth != b->depth || a->desc.width != b->desc.width || a->desc.height != b->desc.height || !copy_whole(from, a) || !copy_whole(to, b))) { copy_now(a, b, &told, from, to, flags); return; }
    if (nlater == 8) copy_wanted(later[0].b);
    image_unpack(a);
    later[nlater++] = (struct Later){ a, b, told, *from, *to, flags, gpu_frame };
    copies.put_off++;
    static uint32_t said;
    if (gpu_frame - 1000 >= said + 300) {
        said = gpu_frame - 1000;
        printf("draw: copies put off: %u, made %u, never needed %u, left out %u; read from where they come from %u times\n", (unsigned)copies.put_off, (unsigned)copies.made, (unsigned)copies.never, (unsigned)copies.left_out, (unsigned)copies.straight);
    }
}

static void clear(const PictureRef *p, const uint32_t *rgba) {
    Image *h = image_find(p->texture, true);
    GX2ColorBuffer b;
    float f[4];
    if (h) copy_rewrites(h, h->shape.levels == 1 && h->surface.depth == 1);
    if (!h || !image_color(h, &p->view, &b)) return;
    memcpy(f, rgba, 16);
    if (late_clears() && view_whole(&p->view, h)) {
        if (ncleared == 4) clear_wanted(cleared[0].h);
        cleared[ncleared++] = (struct Cleared){ h, *p, { f[0], f[1], f[2], f[3] } };
        clears.put_off++;
        static uint32_t said;
        if (gpu_frame - 1000 >= said + 300) {
            said = gpu_frame - 1000;
            printf("draw: clears put off: %u, made %u, never needed %u, painted over %u\n", (unsigned)clears.put_off, (unsigned)clears.made, (unsigned)clears.never, (unsigned)clears.covered);
        }
        return;
    }
    static uint32_t told;
    if (late_clears() && told++ < 6) printf("draw: a clear that can't wait: %ux%u, target %d, levels %u, layers %u, depth %u, view %#x (format %#x, the picture's %#x)\n", (unsigned)h->desc.width, (unsigned)h->desc.height,
        h->target, (unsigned)h->shape.levels, (unsigned)h->shape.layers, (unsigned)h->surface.depth, (unsigned)p->view.set, (unsigned)p->view.format, (unsigned)h->desc.format);
    GX2ClearColor(&b, f[0], f[1], f[2], f[3]);
    gpu_state();
    image_written(h);
}

static void command(const Cmd *r);
// ZLAU_TRACE_VERTICES=1: the first corner of what is drawn, or the thing's own values when it is drawn many times
static void trace_vertices(const DrawCall *c) {
    for (uint32_t i = 0; i < st.nattribs; i++) {
        const VertexAttribState *a = &st.attrib[i];
        const BufferRange *r = &st.vertex[a->stream & 15];
        uint32_t stride = st.stream[a->stream & 15].stride, at = a->offset + (st.stream[a->stream & 15].divisor ? c->base_instance : 0) * stride;
        printf(" in%u format %x stream %u at %x+%x of %x stride %u per %u:", (unsigned)i, (unsigned)a->format, (unsigned)a->stream, (unsigned)r->address, (unsigned)at, (unsigned)r->size, (unsigned)stride, (unsigned)st.stream[a->stream & 15].divisor);
        for (uint32_t o = 0; o < 16 && r->address && at + o + 4 <= r->size; o += 4) { uint32_t w = g_ld32(r->address + at + o); float f; memcpy(&f, &w, 4); printf(" %x=%g", (unsigned)w, (double)f); }
        const uint32_t *p = vertex_at[a->stream & 15];
        if (p && (const uint8_t *)p != gptr(r->address)) { printf(" copy at %p:", (const void *)p); for (uint32_t k = 0; k < r->size / 4 && k < 64; k++) printf(" %08x", (unsigned)p[k]); }
        printf("\n");
    }
}
static void trace_inputs(void) {                        // what the pixel shader of a draw is given
    const Shader *s = shader_now();
    if (!s || !color) return;
    for (uint32_t i = 0; i < PICTURES; i++) {
        uint32_t index = picture_index(s->e, i);
        if (picture_unit(s->e, i) == NOT_USED || index >= 32) continue;
        uint32_t handle = st.texture[PIXEL][index], id = handle & 0xFFFFF;
        const TexturePoolEntry *e = handle && st.textures && id < st.textures->count ? &((const TexturePoolEntry *)st.textures->entries)[id] : NULL;
        const Image *h = e ? image_find((uint32_t)e->texture, false) : NULL;
        if (h && h->shape.layers == 6 && getenv("ZLAU_TRACE_VS")) {
            static uint32_t last[8]; static int nlast; bool old = nlast == 8;
            for (int j = 0; j < nlast; j++) old |= last[j] == h->address;
            if (!old) { extern void cube_print(const Image *); last[nlast++] = h->address; printf("\n"); cube_print(h); }
        }
        if (!h) printf(" t%u: handle %#x, nothing;", (unsigned)index, (unsigned)handle);
        else if (getenv("ZLAU_TRACE_VS") && strtoul(getenv("ZLAU_TRACE_VS"), NULL, 16) == (uint32_t)(st.program.hash[0] >> 32)) {
            uint32_t full = 0, there = 0;               // how much of it is not zero, in the game's memory and in the chip's copy
            for (uint32_t o = 0; o + 4 <= h->size; o += 4) full += g_ld32(h->address + o) != 0;
            const uint32_t *w = h->surface.image;
            for (uint32_t o = 0; w && o < h->bytes / 4; o++) there += w[o] != 0;
            printf(" t%u: %dx%d f%x at %x: %u of %u words not 0, the copy: %u of %u, filled %d, swizzles %x %x %x %x, comp %x;", (unsigned)index, (int)h->desc.width, (int)h->desc.height, (unsigned)h->desc.format,
                   (unsigned)h->address, (unsigned)full, (unsigned)h->size / 4, (unsigned)there, (unsigned)h->bytes / 4, h->filled, h->desc.swizzle[0], h->desc.swizzle[1], h->desc.swizzle[2], h->desc.swizzle[3], (unsigned)h->surface.format);
            const TextureView *v = &e->view;
            const TexDesc *g = &((const Texture *)gptr(e->texture))->d;
            printf(" the game's own: format %x swizzle %x %x %x %x;", (unsigned)g->format, g->swizzle[0], g->swizzle[1], g->swizzle[2], g->swizzle[3]);
            printf(" view set %x target %x format %x swizzle %x %x %x %x;", (unsigned)v->set, (unsigned)v->target, (unsigned)v->format, v->swizzle[0], v->swizzle[1], v->swizzle[2], v->swizzle[3]);
            for (uint32_t o = 0, k = 0; o + 4 <= h->size && k < 24; o += 4) if (g_ld32(h->address + o)) { printf(" %x", (unsigned)g_ld32(h->address + o)); k++; }
        }
        else printf(" t%u: %dx%dx%u f%x%s at %x;", (unsigned)index, (int)h->desc.width, (int)h->desc.height, (unsigned)h->surface.depth, (unsigned)h->desc.format, h->gpu_wrote ? " drawn" : "", (unsigned)h->address);
    }
    for (int k = 0; k < 14; k++) if (s->e->fs_cbuf[k + 3] != NOT_USED) printf(" u%d: %x+%x;", k, (unsigned)st.uniform[PIXEL][k].address, (unsigned)st.uniform[PIXEL][k].size);
    for (int k = 0; k < 16; k++) if (st.storage[PIXEL][k].address) printf(" s%d: %x+%x;", k, (unsigned)st.storage[PIXEL][k].address, (unsigned)st.storage[PIXEL][k].size);
    if (table_at[0]) {
        const uint32_t *w = table_at[0]->surface.image;
        uint32_t row = (table_at[0]->surface.height - 1) * 1024;
        printf(" table %ux%u at %p: %x %x %x %x, end %x %x;", (unsigned)table_at[0]->surface.width, (unsigned)table_at[0]->surface.height, (const void *)w, (unsigned)w[0], (unsigned)w[1], (unsigned)w[2], (unsigned)w[3],
               (unsigned)w[row], (unsigned)w[row + 4]);
        table_at[0] = NULL;
    }
    printf("\n");
    static uint32_t most;
    if (!most) most = getenv("ZLAU_TRACE_BYTES") ? (uint32_t)strtoul(getenv("ZLAU_TRACE_BYTES"), NULL, 0) : 0x40;
    static const char *vs;                              // ZLAU_TRACE_VS=first 8 digits of a vertex shader, or more with commas: what it reads, as it is in memory; ZLAU_TRACE_BYTES of each
    if (!vs) vs = getenv("ZLAU_TRACE_VS") ? getenv("ZLAU_TRACE_VS") : "";
    char name[9];
    snprintf(name, sizeof name, "%08x", (unsigned)(st.program.hash[0] >> 32));
    if (*vs && strstr(vs, name)) {
        uint32_t streams = 0;                           // (the others may be left from something that is gone)
        for (uint32_t k = 0; k < st.nattribs; k++) streams |= 1u << (st.attrib[k].stream & 15);
        if (s->e->vs_cbuf[1] != NOT_USED) {             // the constants that come with the shader
            uint32_t at = st.program.code[VERTEX] + g_ld32(st.program.control[VERTEX] + 0x700), n = g_ld32(st.program.control[VERTEX] + 0x6FC);
            printf("vsc code %x control %x at %x size %x, the hash is now %08x:", (unsigned)st.program.code[VERTEX], (unsigned)st.program.control[VERTEX], (unsigned)at, (unsigned)n,
                   (unsigned)(shader_hash(st.program.code[VERTEX], st.program.control[VERTEX]) >> 32));
            for (uint32_t o = 0; o < n && o < 0x400u; o += 4) printf(" %x", (unsigned)g_ld32(at + o));
            printf("\n");
        }
        for (int k = 0; k < 16; k++) {
            const BufferRange *b = &st.storage[VERTEX][k];
            if (!b->address || s->e->vs_storage == NOT_USED) continue;
            printf("vss%d", k);
            for (uint32_t o = 0; o < b->size && o < 0x400u; o += 4) printf(" %x", (unsigned)g_ld32(b->address + o));
            printf("\n");
        }
        for (int k = 0; k < 30; k++) {
            const BufferRange *b = k < 14 ? &st.uniform[VERTEX][k] : &st.vertex[k - 14];
            if (!b->address || (k < 14 ? s->e->vs_cbuf[k + 3] == NOT_USED : !(streams >> (k - 14) & 1))) continue;
            printf("%s%d", k < 14 ? "vsu" : "vsa", k < 14 ? k : k - 14);
            for (uint32_t o = 0; o < b->size && o < (k < 14 && most < 0x800 ? 0x800u : most); o += 4) printf(" %x", (unsigned)g_ld32(b->address + o));
            printf("\n");
        }
    }
    static uint32_t shown[64];                          // the numbers in the blocks, once per place
    static int n;
    for (int k = 0; k < 14; k++) {
        uint32_t a = st.uniform[PIXEL][k].address, size = st.uniform[PIXEL][k].size;
        bool old = !a || s->e->fs_cbuf[k + 3] == NOT_USED || n == 64;
        for (int i = 0; i < n; i++) old |= shown[i] == a;
        if (old) continue;
        shown[n++] = a;
        for (uint32_t o = 0; o < size && o < 0x480; o += 16) {
            float f[4];
            for (int i = 0; i < 4; i++) { uint32_t w = g_ld32(a + o + 4 * (uint32_t)i); memcpy(&f[i], &w, 4); }
            printf(" b%x[%u] %g %g %g %g\n", (unsigned)a, (unsigned)(o / 16), (double)f[0], (double)f[1], (double)f[2], (double)f[3]);
        }
    }
}
// ZLAU_PROBE=1: something jams the graphics chip on the console (it gives up after a second and drops the frame). The first two times each pair of shaders and
// each other command is used, it is waited for, and so is everything in the frames after a jam. What jams is named in the log, and left out from then on.
static uint32_t probe_until;
void gpu_jammed(void) { probe_until = gpu_frame + 4; }
static uint32_t drain(void) {
    OSTime t = OSGetSystemTime();
    GX2Flush();
    GX2DrawDone();
    return (uint32_t)OSTicksToMilliseconds(OSGetSystemTime() - t);
}
// ZLAU_TEST_JAM=the first half of a pixel shader's number, in hex: pretend that it jams the chip as long as its first texture is there
static uint32_t pretend(void) {
    static int64_t which = -1;
    if (which < 0) which = getenv("ZLAU_TEST_JAM") ? strtoll(getenv("ZLAU_TEST_JAM"), NULL, 16) : 0;
    return which && (uint32_t)(st.program.hash[1] >> 32) == (uint32_t)which && !(without.textures & 1) ? 1000 : 0;
}
// The same draw again, each time without something else: what it doesn't jam without is to blame
static void probe_why(const Cmd *r) {
    static int times;
    const Shader *s = shader_now();
    if (!s || times++ >= 4) return;
    for (int k = 0; k < 6 + PICTURES; k++) {
        static const char *const names[6] = { "the same again", "without blending", "without depth and stencil", "without its tables", "only 3 corners", "without textures" };
        if (k >= 6 && picture_unit(s->e, (uint32_t)k - 6) == NOT_USED) continue;
        memset(&without, 0, sizeof without);
        without.blending = k == 1; without.tests = k == 2; without.tables = k == 3; without.most = k == 4;
        without.textures = k == 5 ? 0x1FFFF : k >= 6 ? 1u << (k - 6) : 0;
        gpu_state();
        command(r);
        uint32_t ms = drain() + pretend();
        if (k < 6) printf("probe: %s: %s (%u ms)\n", names[k], ms > 700 ? "JAMS" : "fine", (unsigned)ms);
        else printf("probe: without texture %d: %s (%u ms)\n", k - 6, ms > 700 ? "JAMS" : "fine", (unsigned)ms);
    }
    memset(&without, 0, sizeof without);
}
static void probe(const Cmd *r) {
    static struct { uint64_t a, b; uint32_t uses; bool bad; } seen[1024];
    static int n;
    uint64_t a = r->op == CMD_DRAW ? st.program.hash[0] : r->op, b = r->op == CMD_DRAW ? st.program.hash[1] : r->sub;
    int k = 0;
    while (k < n && (seen[k].a != a || seen[k].b != b)) k++;
    if (k == n) { if (n == 1024) { command(r); return; } seen[n].a = a; seen[n++].b = b; }
    if (seen[k].bad) return;
    if (seen[k].uses >= 2 && gpu_frame >= probe_until) { command(r); return; }
    uint32_t before = drain(), f = gpu_frame - 1000;
    if (before > 700) printf("probe: [%u] JAM of %u ms before %08x %08x\n", (unsigned)f, (unsigned)before, (unsigned)(a >> 32), (unsigned)(b >> 32));
    command(r);
    uint32_t ms = drain() + (r->op == CMD_DRAW ? pretend() : 0);
    if (!seen[k].uses++ || ms > 700) {
        if (r->op == CMD_DRAW) printf("probe: [%u] draw %08x %08x mode %u index %u count %u x%u, target %ux%u format %#x, %u ms\n", (unsigned)f, (unsigned)(a >> 32), (unsigned)(b >> 32), (unsigned)r->d[0],
                                      (unsigned)r->d[1], (unsigned)r->d[3], (unsigned)r->d[7], (unsigned)width, (unsigned)height, color ? (unsigned)color->desc.format : 0, (unsigned)ms);
        else printf("probe: [%u] command %u.%u, %u ms\n", (unsigned)f, r->op, r->sub, (unsigned)ms);
    }
    if (ms > 700) {
        printf("probe: that one JAMS the graphics chip: left out from now on\n");
        if (r->op == CMD_DRAW) { trace_inputs(); printf("\n"); probe_why(r); }
        seen[k].bad = true;
        gpu_jammed();
        gpu_state();
    }
}
// ZLAU_PASSES=600,1300,...: in these frames the log says how long the GPU took for each target it drew into, and in the frame after each of them how long for
// each draw. The GPU notes its own clock before and after; it starts with nothing to do, so its work is not mixed with what came before. (Together that is more
// than a normal frame takes: there it already starts the next thing while it finishes the last.)
static uint32_t pass_draws, pass_corners, pass_all, target_draws;
static int passes_at[16], passes_n = -1, pass_frame = -1;
static uint64_t *gpu_clock;                             // [0] and [8]: each in its own 64 bytes, so the CPU never writes back over what the GPU wrote
extern void GX2SampleTopGPUCycle(uint64_t *), GX2SampleBottomGPUCycle(uint64_t *);      // (in the library, but not in its headers)
extern uint64_t GX2GPUTimeToCPUTime(uint64_t);
extern void GX2QueryBegin(uint32_t, void *), GX2QueryEnd(uint32_t, void *);             // (the same; 0 = pixels that pass the depth test, for the CPU)
extern BOOL GX2QueryGetOcclusionResult(const void *, uint64_t *);
static bool counting;
static void *gpu_count;                                 // ZLAU_COUNT=1: how many pixels each of those draws really gives a color
static int passes_kind(void) {                          // 0: not this frame, 1: for each target, 2: for each draw
    if (passes_n < 0) {
        passes_n = 0;
        for (const char *s = getenv("ZLAU_PASSES"); s && *s && passes_n < 16; s = strchr(s, ',') ? strchr(s, ',') + 1 : "") passes_at[passes_n++] = atoi(s);
        if (passes_n) gpu_clock = gpu_alloc(128, 64);
        if (!gpu_clock) passes_n = 0;
    }
    int f = (int)gpu_frame - 1000;
    for (int k = 0; k < passes_n; k++) if (f == passes_at[k] || f == passes_at[k] + 1) return f - passes_at[k] + 1;
    return 0;
}
static OSTime cpu_clock;
static void clock_start(void) {
    if (!gpu_clock) gpu_clock = gpu_alloc(256, 256);
    GX2DrawDone();
    gpu_clock[0] = gpu_clock[8] = 0;
    DCFlushRange(gpu_clock, 128);
    cpu_clock = OSGetSystemTime();
    GX2SampleTopGPUCycle(&gpu_clock[0]);
}
static void count_start(void) {
    static int counts = -1;
    if (counts < 0 && (counts = getenv("ZLAU_COUNT") != NULL)) gpu_count = gpu_alloc(256, 256);
    if (gpu_count) { counting = true; GX2QueryBegin(0, gpu_count); }
}
static uint32_t clock_stop(void) {                      // microseconds
    GX2SampleBottomGPUCycle(&gpu_clock[8]);
    if (counting) GX2QueryEnd(0, gpu_count);
    GX2Flush();
    GX2DrawDone();
    uint32_t cpu = (uint32_t)OSTicksToMicroseconds(OSGetSystemTime() - cpu_clock);
    DCInvalidateRange(gpu_clock, 128);
    uint64_t a = gpu_clock[0], b = gpu_clock[8];
    static int told;
    if (told < 6) { told++; printf("pass: the GPU's clock %016llx to %016llx, by the CPU's clock %u us\n", (unsigned long long)a, (unsigned long long)b, (unsigned)cpu); }
    if (!a || b <= a || b + 1 == 0) return cpu;                       // (Cemu has no such clock; this also counts writing the commands)
    return (uint32_t)OSTicksToMicroseconds((OSTime)(GX2GPUTimeToCPUTime(b) - GX2GPUTimeToCPUTime(a)));
}
static void pass_end(void) {
    if (passes_kind() == 1 && pass_draws) {
        uint32_t us = clock_stop();
        const Image *h = color ? color : depth;
        pass_all += us;
        printf("pass: [%d] %4u x %4u, view %4.0f x %4.0f, format %#4x%s: %3u draws, %6u corners: %6u us, so far %u\n", pass_frame, (unsigned)width, (unsigned)height, (double)st.viewport[2], (double)st.viewport[3],
               h ? (unsigned)h->desc.format : 0, h && h->fast ? " (fast memory)" : "", (unsigned)pass_draws, (unsigned)pass_corners, (unsigned)us, (unsigned)pass_all);
        clock_start();
    }
    pass_draws = pass_corners = 0;
}
// ZLAU_TARGETS=frame: in that frame, every target is saved when the game goes on to the next one, to compare each step of a picture (as ZLAA's LAA_DUMP_DRAWS_AT)
static void target_save(void) {
    static int at = -1, n;
    if (at < 0) at = getenv("ZLAU_TARGETS") && getenv("ZLAU_RESULT") ? atoi(getenv("ZLAU_TARGETS")) : 0;
    if (!at || (int)gpu_frame - 1000 != at || !color || !target_draws) { target_draws = 0; return; }
    target_draws = 0;
    TextureView v = { .set = VIEW_LEVELS, .num_levels = 1 };
    const GX2Texture *t = image_texture(color, &color->desc, &v, true);
    char name[200];
    snprintf(name, sizeof name, "%s_t%03d_%08x_%ux%u.bmp", getenv("ZLAU_RESULT"), n++, (unsigned)(st.program.hash[1] >> 32), (unsigned)color->desc.width, (unsigned)color->desc.height);
    printf("target: %s, view %.0fx%.0f, format %#x\n", strrchr(name, '/') + 1, (double)st.viewport[2], (double)st.viewport[3], (unsigned)color->desc.format);
    image_flush();
    if (t) gpu_save(t, (float[4]){ 0, 1, 1, 0 }, name);
}
// ZLAU_AGAIN=picture,picture,... (console only): in those, everything drawn between two changes of target is drawn four more times onto what was there before: twice with the chip's
// short-term memory put away before every draw (ZLAU_FLUSH=1), twice only when it has to be. What is in memory after that is compared, and the time taken. The game goes on with the last.
enum { BLOCK = 4096, AGAIN_WORDS = 1 << 18, MOST_BLOCKS = 4400 };
static struct { bool on; uint32_t *cmds, words, draws; typeof(st) before; Image *h[2]; bool packed[2], full; void *pixels[2], *coarse[2]; int at[8], n; } again = { .n = -1 };
static void again_ready(void) {                         // everything the chip has drawn is in memory, and the processor sees it
    GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE), NULL, 0xFFFFFFFF);
    GX2DrawDone();
    for (int i = 0; i < 2; i++) if (again.h[i]) { DCInvalidateRange(again.h[i]->surface.image, again.h[i]->bytes); if (again.h[i]->coarse) DCInvalidateRange(again.h[i]->coarse, again.h[i]->coarse_size); }
}
static bool again_start(void) {
    static uint32_t failed;
    static const Image *too_large;                      // (only the pictures there was no memory for are left out, not the rest of that frame)
    if (!set_targets()) return false;
    if (failed == gpu_frame && too_large && (too_large == color || too_large == depth)) return false;
    bool lost = color && copy_rewrites(color, false);   // (a copy into it that was put off belongs to what was there before)
    if (depth) lost |= copy_rewrites(depth, false);
    if (lost && !set_targets()) return false;
    again.h[0] = color; again.h[1] = depth;
    again.words = again.draws = 0; again.full = false;
    if (!again.cmds && !(again.cmds = malloc(AGAIN_WORDS * 4))) return false;
    again_ready();
    for (int i = 0; i < 2; i++) {
        Image *h = again.h[i];
        again.pixels[i] = again.coarse[i] = NULL;
        if (!h) continue;
        again.pixels[i] = malloc(h->bytes);
        if (h->coarse) again.coarse[i] = malloc(h->coarse_size);
        if (!again.pixels[i] || (h->coarse && !again.coarse[i])) {
            failed = gpu_frame;
            too_large = h;
            printf("again: [%d] no memory for %u KiB\n", (int)gpu_frame - 1000, (unsigned)(h->bytes >> 10));
            for (int k = 0; k <= i; k++) { free(again.pixels[k]); free(again.coarse[k]); }
            return false;
        }
        memcpy(again.pixels[i], h->surface.image, h->bytes);
        if (h->coarse) memcpy(again.coarse[i], h->coarse, h->coarse_size);
        again.packed[i] = h->packed;
    }
    again.before = st;
    gpu_state();
    return again.on = true;
}
static uint32_t again_sums(uint32_t *to, uint32_t *colors) {      // one number for every 4 KiB of the pictures, first the color's
    uint32_t n = 0;
    for (int i = 0; i < 2; i++) {
        const Image *h = again.h[i];
        const uint32_t *w = h ? h->surface.image : NULL;
        for (uint32_t o = 0; h && o < h->bytes && n < MOST_BLOCKS; o += BLOCK, n++) {
            uint32_t s = 2166136261u;
            for (uint32_t k = 0; k < BLOCK / 4 && o + 4 * k < h->bytes; k++) s = (s ^ w[(o >> 2) + k]) * 16777619u;
            to[n] = s;
        }
        if (!i) *colors = n;
    }
    return n;
}
static void again_end(void) {
    if (!again.on) return;
    again.on = false;
    static uint32_t sums[5][MOST_BLOCKS];
    uint32_t us[4], n = 0, colors = 0, differ[2][4] = { { 0 } };
    int usual = flush_always;
    const typeof(st) after = st;
    again_ready();
    for (int k = 0; k < 5 && !again.full; k++) {        // (0: only what was there before)
        for (int i = 0; i < 2; i++) {
            Image *h = again.h[i];
            if (!h) continue;
            memcpy(h->surface.image, again.pixels[i], h->bytes);
            DCFlushRange(h->surface.image, h->bytes);
            if (h->coarse) { memcpy(h->coarse, again.coarse[i], h->coarse_size); DCFlushRange(h->coarse, h->coarse_size); }
            h->packed = again.packed[i];
        }
        GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE), NULL, 0xFFFFFFFF);
        if (!k) { if (again.h[1]) image_unpack(again.h[1]); again_ready(); n = again_sums(sums[0], &colors); continue; }
        st = again.before;
        gpu_state();
        flush_always = k == 1 || k == 3;
        clock_start();
        for (const uint32_t *w = again.cmds, *end = w + again.words; w < end; w += ((const Cmd *)w)->words) command((const Cmd *)w);
        us[k - 1] = clock_stop();
        if (again.h[1]) image_unpack(again.h[1]);       // (packed, the same depth can be written in more than one way)
        again_ready();
        again_sums(sums[k], &colors);
    }
    if (again.full) printf("again: [%d] too much to keep, not compared\n", (int)gpu_frame - 1000);
    else {
        for (uint32_t i = 0; i < n; i++) {
            uint32_t *d = differ[i >= colors];
            d[0] += sums[0][i] != sums[1][i];
            for (int k = 1; k < 4; k++) d[k] += sums[1][i] != sums[k + 1][i];
        }
        printf("again: [%d] %ux%u, %u draws; put away every time: %u and %u us, when needed: %u and %u us; color: %u of %u blocks drawn into, the same way again: %u differ, the other way: %u and %u; depth: %u of %u, %u, %u and %u\n", (int)gpu_frame - 1000,
               again.h[0] ? (unsigned)again.h[0]->desc.width : (unsigned)again.h[1]->desc.width, again.h[0] ? (unsigned)again.h[0]->desc.height : (unsigned)again.h[1]->desc.height, (unsigned)again.draws,
               (unsigned)us[0], (unsigned)us[2], (unsigned)us[1], (unsigned)us[3], (unsigned)differ[0][0], (unsigned)colors, (unsigned)differ[0][2], (unsigned)differ[0][1], (unsigned)differ[0][3],
               (unsigned)differ[1][0], (unsigned)(n - colors), (unsigned)differ[1][2], (unsigned)differ[1][1], (unsigned)differ[1][3]);
    }
    flush_always = usual;
    st = after;
    gpu_state();
    for (int i = 0; i < 2; i++) { free(again.pixels[i]); free(again.coarse[i]); again.pixels[i] = again.coarse[i] = NULL; }
}
static void again_command(const Cmd *r) {               // before each command
    if (again.n < 0) {
        again.n = 0;
        const char *s = gpu_console ? getenv("ZLAU_AGAIN") : NULL;
        while (s && *s && again.n < 8) { again.at[again.n++] = atoi(s); s = strchr(s, ','); if (s) s++; }
    }
    if (!again.n) return;
    bool now = false;
    for (int i = 0; i < again.n; i++) now |= again.at[i] == (int)gpu_frame - 1000;
    bool state = (r->op >= CMD_PROGRAM && r->op <= CMD_VALUE && r->op != CMD_RENDER_TARGETS) || r->op == CMD_DRAW;
    if (again.on && (!now || !state)) again_end();
    if (!now || !state || (!again.on && (r->op != CMD_DRAW || !again_start()))) return;
    if (again.words + r->words > AGAIN_WORDS) { again.full = true; return; }
    memcpy(again.cmds + again.words, r, r->words * 4);
    again.words += r->words;
    again.draws += r->op == CMD_DRAW;
}
void draw_frame_end(void) {                             // before the picture is shown
    again_end();
    target_save();
    if (passes_n > 0) pass_end();
    if (pass_frame >= 0 && passes_n > 0 && passes_kind() == 2) printf("pass: [%d] draw by draw: %u us\n", pass_frame, (unsigned)pass_all);
}
static bool pass_command(const Cmd *r) {                // true: this draw is timed by itself
    int kind = passes_kind();
    if (!kind) return false;
    if (pass_frame != (int)gpu_frame - 1000) { pass_frame = (int)gpu_frame - 1000; pass_all = pass_draws = pass_corners = 0; clock_start(); }
    if (r->op == CMD_RENDER_TARGETS || r->op == CMD_COPY_TEXTURE) pass_end();
    else if (r->op == CMD_DRAW) { pass_draws++; pass_corners += r->d[3] * r->d[7]; }
    return kind == 2 && r->op >= CMD_CLEAR_COLOR;
}
static void pass_draw(const Cmd *r, uint32_t us) {
    pass_all += us;
    uint64_t pixels = 0;
    if (counting && r->op == CMD_DRAW && GX2QueryGetOcclusionResult(gpu_count, &pixels)) printf("pixels: [%d] %u\n", pass_frame, (unsigned)pixels);
    counting = false;
    if (r->op == CMD_DRAW) printf("pass: [%d] %08x %08x %5u corners x%u, view %.0fx%.0f, blending %u: %u us\n", pass_frame, (unsigned)(st.program.hash[0] >> 32), (unsigned)(st.program.hash[1] >> 32),
                                  (unsigned)r->d[3], (unsigned)r->d[7], (double)st.viewport[2], (double)st.viewport[3], (unsigned)st.color.blend_enable, (unsigned)us);
    else if (r->op == CMD_COPY_TEXTURE) {
        ImageRef i[2];
        memcpy(i, r->d, sizeof i);
        const Image *a = image_find(i[0].p.texture, false), *b = image_find(i[1].p.texture, false);
        printf("pass: [%d] command %u: %u us", pass_frame, r->op, (unsigned)us);
        if (a && b) printf(", copy of %dx%dx%d from %ux%u format %#x%s to %ux%u format %#x%s, flags %u", (int)i[0].size[0], (int)i[0].size[1], (int)i[0].size[2], (unsigned)a->desc.width, (unsigned)a->desc.height, (unsigned)a->desc.format,
                           a->fast ? " (fast)" : "", (unsigned)b->desc.width, (unsigned)b->desc.height, (unsigned)b->desc.format, b->fast ? " (fast)" : "", (unsigned)r->d[sizeof i / 4]);
        printf("\n");
    } else printf("pass: [%d] command %u: %u us\n", pass_frame, r->op, (unsigned)us);
}
// ZLAU_WHY=us: in the frames of ZLAU_PASSES each draw that takes longer is made again, each time without something else, to see what costs the time.
// (What was drawn has the same depth, so the same pixels get their color again.)
static void pass_why(const Cmd *r, uint32_t us) {
    static int limit = -1, times, splits;
    if (limit < 0) { limit = getenv("ZLAU_WHY") ? atoi(getenv("ZLAU_WHY")) : 0; splits = getenv("ZLAU_SPLITS") != NULL; }
    const Shader *s = shader_now();
    if (splits && s) {                                  // ZLAU_SPLITS=1: only this: with other shares of the registers for vertices and pixels
        static const uint8_t vertex[9] = { 80, 80, 48, 32, 24, 16, 128, 180, 216 };
        printf("split: [%d] %08x %08x %u corners, registers %u %u:", pass_frame, (unsigned)(st.program.hash[0] >> 32), (unsigned)(st.program.hash[1] >> 32), (unsigned)(r->d[3] * r->d[7]),
               (unsigned)(s->vs->regs.sq_pgm_resources_vs & 0xFF), (unsigned)(s->ps->regs.sq_pgm_resources_ps & 0xFF));
        for (int k = 0; k < 9; k++) {
            uint32_t v = vertex[k], p = 248 - v;
            if ((s->ps->regs.sq_pgm_resources_ps & 0xFF) > p || (s->vs->regs.sq_pgm_resources_vs & 0xFF) > v) { printf(" -"); continue; }
            gpu_state();
            GX2SetShaderModeEx(GX2_SHADER_MODE_UNIFORM_BLOCK, v, 0x40, 0, 0, p, 0xC0);
            clock_start();
            command(r);
            printf(" %u", (unsigned)clock_stop());
        }
        printf("\n");
        gpu_state();
        return;
    }
    if (!limit || (int)us < limit || !s || times++ >= 24) return;
    printf("why: [%d] %08x %u corners, %u us; without:", pass_frame, (unsigned)(st.program.hash[1] >> 32), (unsigned)r->d[3], (unsigned)us);
    for (int k = 0; k < 6 + PICTURES; k++) {
        static const char *const names[6] = { "nothing", "slant", "anything (again)", "depth test", "most corners", "textures" };
        if (k >= 6 && picture_unit(s->e, (uint32_t)k - 6) == NOT_USED) continue;
        memset(&without, 0, sizeof without);
        without.slant = k == 1; without.tests = k == 3; without.most = k == 4;
        without.textures = k == 5 ? 0x1FFFF : k >= 6 ? 1u << (k - 6) : 0;
        gpu_state();
        clock_start();
        command(r);
        uint32_t t = clock_stop();
        if (k < 6) printf(" %s %u,", names[k], (unsigned)t); else printf(" t%d %u,", k - 6, (unsigned)t);
    }
    memset(&without, 0, sizeof without);
    static const uint8_t room[5] = { 24, 48, 96, 136, 200 };    // registers for pixels: how many groups of them can be on their way at once
    for (int k = 0; k < 5; k++) {
        gpu_state();
        GX2SetShaderModeEx(GX2_SHADER_MODE_UNIFORM_BLOCK, 248u - room[k] < 0x50 ? 248u - room[k] : 0x50, 0x40, 0, 0, room[k], 0xC0);
        if (s->ps->regs.sq_pgm_resources_ps % 256 > room[k] || s->vs->regs.sq_pgm_resources_vs % 256 > 248u - room[k]) continue;
        clock_start();
        command(r);
        printf(" registers %u: %u,", room[k], (unsigned)clock_stop());
    }
    for (int k = 2; k < 12; k++) {
        if (!shaders_side(k)) continue;
        const Shader *o = shader_now();
        if (o) for (int twice = 0; twice < 2; twice++) {
            gpu_state();
            clock_start();
            command(r);
            uint32_t t = clock_stop();
            if (twice) printf(" race %d: %u,", k - 1, (unsigned)t);
        }
        shaders_side(0);
    }
    printf("\n");
    gpu_state();
    for (uint32_t i = 0; i < PICTURES; i++) {
        uint32_t index = picture_index(s->e, i), handle = picture_unit(s->e, i) != NOT_USED && index < 32 ? st.texture[PIXEL][index] : 0, id = handle & 0xFFFFF, sampler = handle >> 20;
        if (!handle || !st.textures || !st.textures->entries || id >= st.textures->count) continue;
        const Image *h = image_find((uint32_t)((const TexturePoolEntry *)st.textures->entries)[id].texture, false);
        const SamplerDesc *d = st.samplers && st.samplers->entries && sampler < st.samplers->count ? &((const SamplerDesc *)st.samplers->entries)[sampler] : NULL;
        if (h) printf("why:   t%u: %ux%ux%u format %#x to %#x, %u levels, tiles %u, %s; filter %u %u, slant %g, bias %g, levels %g to %g, wrap %u %u\n", (unsigned)i, (unsigned)h->surface.width, (unsigned)h->surface.height,
                      (unsigned)h->surface.depth, (unsigned)h->desc.format, (unsigned)h->surface.format, (unsigned)h->surface.mipLevels, (unsigned)h->surface.tileMode, h->fast ? "fast" : "slow",
                      d ? (unsigned)d->min_filter : 99, d ? (unsigned)d->mag_filter : 99, d ? (double)d->max_anisotropy : 0, d ? (double)d->lod_bias : 0, d ? (double)d->lod_min : 0, d ? (double)d->lod_max : 0,
                      d ? (unsigned)d->wrap[0] : 99, d ? (unsigned)d->wrap[1] : 99);
    }
}
// ZLAU_TWO=another shaders.pak (console only: Cemu's pictures aren't in memory): in the frames of ZLAU_PASSES that are drawn draw by draw, each draw whose shaders differ
// between the two files is made three times onto the same picture: with ours, with ours again, with the other's. Then the pixels are compared, as numbers. The game goes on with ours.
static void two_read(const Image *h) {
    GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE), NULL, 0xFFFFFFFF);
    GX2DrawDone();
    DCInvalidateRange(h->surface.image, h->bytes);
}
static void two_write(const Image *h, const void *from) {
    memcpy(h->surface.image, from, h->bytes);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, h->surface.image, h->bytes);             // (with the address: from NULL on, the console stops here)
    GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE), NULL, 0xFFFFFFFF);
}
typedef struct { uint32_t pixels, by[4], most; } Two;   // by: how many are off by 1 step, 2, 3 to 8, more
static Two two_compare(const Image *h, const uint8_t *b) {
    Two t = { 0 };
    const uint8_t *a = h->surface.image;
    uint32_t bytes = h->fmt->bytes, kind = (uint32_t)h->surface.format & 0x3F;
    for (uint32_t i = 0; i + bytes <= h->bytes; i += bytes) {
        if (!memcmp(a + i, b + i, bytes)) continue;
        uint32_t most = 0;
        if (kind == 0x16) {                             // 11, 11 and 10 bits: a step is the next number there is
            uint32_t x = __builtin_bswap32(*(const uint32_t *)(a + i)), y = __builtin_bswap32(*(const uint32_t *)(b + i));
            for (int k = 0; k < 3; k++) { int d = (int)(x >> k * 11 & 0x7FF) - (int)(y >> k * 11 & 0x7FF); if ((uint32_t)abs(d) > most) most = (uint32_t)abs(d); }
        } else if (kind == 0x20 || kind == 0x10 || kind == 0x06) for (uint32_t k = 0; k < bytes; k += 2) {
            int d = (a[i + k] | a[i + k + 1] << 8) - (b[i + k] | b[i + k + 1] << 8);
            if ((uint32_t)abs(d) > most) most = (uint32_t)abs(d);
        } else for (uint32_t k = 0; k < bytes; k++) { int d = a[i + k] - b[i + k]; if ((uint32_t)abs(d) > most) most = (uint32_t)abs(d); }
        t.pixels++; t.by[most <= 1 ? 0 : most == 2 ? 1 : most <= 8 ? 2 : 3]++;
        if (most > t.most) t.most = most;
    }
    return t;
}
static bool two_draw(const Cmd *r) {                    // false: it has to be drawn as always
    static int on = -1;
    if (on < 0) on = getenv("ZLAU_TWO") != NULL && gpu_console;
    const bool lists = gpu_console && trimming() == 2;
    if (r->op != CMD_DRAW || (!on && !lists)) return false;
    if (lists) {                                        // the same program, with the game's lists of lamps
        const Shader *a = shader_now();
        if (!a || !trim.tiles || a->e->fs_cbuf[17] == NOT_USED) return false;
        bool reads = false;
        for (int i = 0; i < 16; i++) reads |= st.storage[PIXEL][i].address == trim.lists && st.storage[PIXEL][i].size;
        if (!reads) return false;
    } else {
        if (!shaders_side(1)) return false;
        const Shader *b = shader_now();
        shaders_side(0);
        const Shader *a = shader_now();
        if (!a || !b || shader_same(a, b)) return false;
    }
    unsigned vs = (unsigned)(st.program.hash[0] >> 32), ps = (unsigned)(st.program.hash[1] >> 32);
    if (!set_targets() || !color) { printf("two: [%d] %08x %08x: only depth, not compared\n", pass_frame, vs, ps); return false; }
    if (copy_rewrites(color, false)) set_targets();
    uint32_t f = st.ds.depth_func;
    if (depth && st.ds.depth_test && st.ds.depth_write && (f == 2 || f == 5 || f == 6)) { printf("two: [%d] %08x %08x: can't be drawn twice, not compared\n", pass_frame, vs, ps); return false; }
    uint8_t *before = malloc(color->bytes), *first = malloc(color->bytes);
    if (!before || !first) { printf("two: no memory for %u KiB\n", (unsigned)(color->bytes >> 10)); free(before); free(first); return false; }
    const Image *h = color;
    two_read(h); memcpy(before, h->surface.image, h->bytes);
    command(r);
    two_read(h); memcpy(first, h->surface.image, h->bytes);
    Two drawn = two_compare(h, before);
    two_write(h, before); gpu_state(); command(r); two_read(h);
    Two again = two_compare(h, first);
    two_write(h, before); if (lists) trim_swap(); else shaders_side(1); gpu_state(); command(r); if (lists) trim_swap(); else shaders_side(0); two_read(h);
    Two other = two_compare(h, first);
    two_write(h, first); gpu_state();
    printf("two: [%d] %08x %08x, format %#x: %u pixels drawn; again: %u differ; the other: %u differ, by 1 step %u, 2 %u, to 8 %u, more %u, most %u\n", pass_frame, vs, ps, (unsigned)h->surface.format, (unsigned)drawn.pixels, (unsigned)again.pixels,
           (unsigned)other.pixels, (unsigned)other.by[0], (unsigned)other.by[1], (unsigned)other.by[2], (unsigned)other.by[3], (unsigned)other.most);
    free(before); free(first);
    return true;
}
// ZLAU_STORY=frame: who draws into what and reads what in that frame, one line for each change (pictures the GPU makes, by their address in the game)
static void story(const Cmd *r) {
    static int at = -1;
    static char last[600];
    if (at < 0) at = getenv("ZLAU_STORY") ? atoi(getenv("ZLAU_STORY")) : 0;
    bool tell = at && ((int)gpu_frame - 1000 == at || (int)gpu_frame - 1000 == at + 1);
    if (!tell && !dark_on()) return;                    // (dark_wiiu.c keeps the last ones, and tells them if the picture turns out to flicker)
    char s[600];
    int n = 0;
    if (r->op == CMD_COPY_TEXTURE) {
        ImageRef i[2];
        memcpy(i, r->d, sizeof i);
        const Image *a = image_find(i[0].p.texture, false), *b = image_find(i[1].p.texture, false);
        if (a && b) n = snprintf(s, sizeof s, "COPY %08x (%ux%u %x) to %08x (%ux%u %x)", (unsigned)a->address, (unsigned)a->desc.width, (unsigned)a->desc.height, (unsigned)a->desc.format, (unsigned)b->address, (unsigned)b->desc.width, (unsigned)b->desc.height, (unsigned)b->desc.format);
    } else if (r->op == CMD_CLEAR_COLOR || r->op == CMD_CLEAR_DEPTH_STENCIL) {
        const Image *a = image_find(r->op == CMD_CLEAR_COLOR ? st.targets.color[0].texture : st.targets.depth.texture, true);
        n = snprintf(s, sizeof s, "CLEAR %08x, scissor %d %d %d %d", a ? (unsigned)a->address : 0, (int)st.scissor[0], (int)st.scissor[1], (int)st.scissor[2], (int)st.scissor[3]);
    } else if (r->op == CMD_DRAW) {
        n = snprintf(s, sizeof s, "draw into %08x:%08x (%x), depth %08x%s%s, reads", color ? (unsigned)color->address : 0, color ? (unsigned)color->surface.image : 0, color ? (unsigned)color->desc.format : 0, depth ? (unsigned)depth->address : 0,
                     depth && st.ds.depth_test ? " tested" : "", depth && st.ds.depth_test && st.ds.depth_write ? " WRITTEN" : "");
        Shader *k = shader_now();
        for (uint32_t i = 0; k && i < PICTURES && n < 500; i++) {
            uint32_t index = picture_index(k->e, i), id = index < 32 ? st.texture[PIXEL][index] & 0xFFFFF : 0;
            if (picture_unit(k->e, i) == NOT_USED || !id || !st.textures || id >= st.textures->count) continue;
            const Image *h = image_find((uint32_t)((const TexturePoolEntry *)st.textures->entries)[id].texture, false);
            if (h && h->target) n += snprintf(s + n, sizeof s - (size_t)n, " %08x:%08x", (unsigned)h->address, (unsigned)h->surface.image);
            else if (h && h->bytes > 1u << 20) n += snprintf(s + n, sizeof s - (size_t)n, " (%08x:%08x)", (unsigned)h->address, (unsigned)h->surface.image);
        }
    }
    if (n && strcmp(s, last)) { if (tell) printf("story: [%d] %s\n", (int)gpu_frame - 1000, s); dark_note("story: %s", s); strcpy(last, s); }
}
void draw_command(const Cmd *r) {
    again_command(r);
    if (r->op == CMD_RENDER_TARGETS || r->op == CMD_COPY_TEXTURE) target_save(); else if (r->op == CMD_DRAW) target_draws++;
    bool timed = pass_command(r);
    static int from = -1, to, only;                     // ZLAU_TRACE=first frame,last frame: every command to the log, and waited for (ZLAU_TRACE_DRAWS=1: only what is blended, and compute shaders)
    if (from < 0) { const char *s = getenv("ZLAU_TRACE"); from = to = 0; if (s) sscanf(s, "%d,%d", &from, &to); only = getenv("ZLAU_TRACE_DRAWS") != NULL; }
    int f = (int)gpu_frame - 1000;
    bool trace = to && f >= from && f <= to && (!only || (r->op == CMD_DRAW && st.color.blend_enable & 1) || r->op == CMD_DISPATCH);
    if (trace) {
        const uint32_t *d = r->d;
        if (r->op == CMD_DRAW) printf("[%d] draw mode %u index %u first %u count %u base %d x%u, shaders %08x %08x, target %ux%u, blending %u, %u jobs\n", f, (unsigned)d[0], (unsigned)d[1], (unsigned)d[2], (unsigned)d[3], (int)d[5], (unsigned)d[7],
                                      (unsigned)(st.program.hash[0] >> 32), (unsigned)(st.program.hash[1] >> 32), (unsigned)width, (unsigned)height,
                                      (unsigned)st.color.blend_enable, (unsigned)gpu_lined_up());
        else {
            printf("[%d] command %u.%u:", f, r->op, r->sub);
            for (uint32_t i = 0; i + 1 < r->words && i < 24; i++) printf(" %x", (unsigned)d[i]);
            printf("\n");
        }
        fflush(stdout);
    }
    if (trace) { extern void log_wait(void); log_wait(); }
    static int probing = -1;
    if (probing < 0) probing = getenv("ZLAU_PROBE") && atoi(getenv("ZLAU_PROBE"));
    if (timed) { clock_start(); count_start(); }
    if (probing && (r->op == CMD_DRAW || r->op >= CMD_CLEAR_COLOR)) probe(r);
    else if (!timed || !two_draw(r)) command(r);
    if (timed) { uint32_t us = clock_stop(); pass_draw(r, us); if (r->op == CMD_DRAW) pass_why(r, us); }
    story(r);
    static int each = -1;                               // ZLAU_TARGETS_EACH=n: with ZLAU_TARGETS, after each of the first n draws into pictures as large as the screen
    if (each < 0) each = getenv("ZLAU_TARGETS_EACH") ? atoi(getenv("ZLAU_TARGETS_EACH")) : 0;
    if (each && r->op == CMD_DRAW && color && width == 1280 && (int)gpu_frame - 1000 == atoi(getenv("ZLAU_TARGETS"))) { each--; target_save(); gpu_changed(); }
    if (trace && r->op == CMD_DRAW) trace_inputs();
    if (trace && r->op == CMD_DRAW && getenv("ZLAU_TRACE_VERTICES")) { DrawCall c; memcpy(&c, r->d, sizeof c); printf(" base instance %u\n", (unsigned)c.base_instance); trace_vertices(&c); if (c.index_type == 1) { printf(" corners at %x:", (unsigned)c.indices); for (uint32_t i = 0; i < c.count && i < 72; i++) printf(" %u", (unsigned)__builtin_bswap16(((const uint16_t *)gptr(c.indices))[i])); printf("\n"); } }
    if (trace && r->op >= CMD_CLEAR_COLOR) { GX2DrawDone(); printf("[%d] done\n", f); fflush(stdout); }
}
// The game's compute shaders, done by the processor: one by hand, the others as tools/m6/compute.py turned them into C (a build without
// shaders doesn't have those). They write right away, while the GPU may still draw the frame before: at worst a particle is one step ahead there.
extern const ComputeEntry compute_table[] __attribute__((weak));
static bool compute_c(const uint32_t groups[3]) {
    const ComputeEntry *e = compute_table;
    if (!e) return false;
    while (e->run && e->hash != st.compute.hash[0]) e++;
    if (!e->run) return false;
    static ComputeIn in;
    const BufferRange *u = st.uniform[COMPUTE], *s = st.storage[COMPUTE];
    in.mem = guest_mem;
    memset(in.first, 0, sizeof in.first);
    memcpy(in.first[32], groups, 12);
    for (int i = 0; i < 14; i++) {
        in.block[i] = gptr(u[i].address); in.size[i] = u[i].address ? u[i].size : 0;
        if (in.size[i]) { in.first[33 + i][0] = u[i].address; in.first[33 + i][1] = 1; in.first[33 + i][2] = u[i].size; }
    }
    for (int i = 0; i < 15; i++) if (s[i].address && s[i].size) { in.first[49 + i][0] = s[i].address; in.first[49 + i][1] = 1; in.first[49 + i][2] = s[i].size; }
    for (uint32_t z = 0; z < groups[2]; z++) for (uint32_t y = 0; y < groups[1]; y++) for (uint32_t x = 0; x < groups[0]; x++) e->run(&in, x, y, z);
    for (int i = 0; i < 15; i++) if (s[i].address && s[i].size)
        GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER | GX2_INVALIDATE_MODE_UNIFORM_BLOCK), gptr(s[i].address), s[i].size);
    return true;
}
// Numbers that this list wrote for the game (gpu_later) and now reads itself
static void numbers(int stage) {
    if (!gpu_numbers()) return;
    bool any = false;
    for (int i = 0; i < 30; i++) {
        const BufferRange *r = i < 14 ? &st.uniform[stage][i] : &st.storage[stage][i - 14];
        if (r->address && r->size && gpu_now(r->address, r->size)) { any = true; gpu_warn(stage == COMPUTE ? "a number written and used in the same list, by compute" : "a number written and used in the same list", r->address); }
    }
    if (stage == VERTEX) for (int i = 0; i < 16; i++) if (st.vertex[i].address && st.vertex[i].size) any |= gpu_now(st.vertex[i].address, st.vertex[i].size);
    if (any) gpu_changed();
}
static void lamps_tell(const uint8_t *view, const uint8_t *lamps, uint32_t size, const uint32_t groups[3], const uint8_t *counts) {     // in the frames of ZLAU_PASSES
    printf("lamps: [%d] %ux%u tiles, size %u; view", (int)gpu_frame - 1000, (unsigned)groups[0], (unsigned)groups[1], (unsigned)size);
    for (uint32_t i = 0x90; i < 0x1C8; i += 4) if (i < 0xC0 || i >= 0x1B0) printf(" %.9g", (double)lamps_f(view + i));
    printf("\n");
    for (uint32_t i = 0; i < LAMPS; i++) if (lamps_u32(lamps + i * LAMP_BYTES + 4)) {
        printf("lamp: %u kind %u on %u:", (unsigned)i, (unsigned)lamps_u32(lamps + i * LAMP_BYTES), (unsigned)lamps_u32(lamps + i * LAMP_BYTES + 4));
        for (uint32_t k = 8; k < LAMP_BYTES; k += 4) printf(" %.9g", (double)lamps_f(lamps + i * LAMP_BYTES + k));
        printf("\n");
    }
    for (uint32_t y = 0; y < groups[1]; y++) {
        printf("tiles:");
        for (uint32_t x = 0; x < groups[0]; x++) printf(" %u", (unsigned)lamps_u32(counts + (y * groups[0] + x) * 4));
        printf("\n");
    }
}
static void compute(const uint32_t groups[3]) {
    const BufferRange *u = st.uniform[COMPUTE], *s = st.storage[COMPUTE];
    uint32_t tiles = groups[0] * groups[1];
    switch (st.compute.hash[0]) {
    case 0xb16e97427f226219: {                          // which lamps shine on which tile of the screen
        if (u[1].size < 0x1C8 || u[7].size < LAMPS * LAMP_BYTES || u[9].size < 4 || s[0].size < tiles * LAMPS_PER_TILE * 4 || s[1].size < tiles * 4) {
            gpu_warn("the lamps' lists: a buffer is missing or too small, tiles", tiles);
            break;
        }
        lamps_sort(gptr(u[1].address), gptr(u[7].address), g_ld32(u[9].address), groups[0], groups[1], gptr(s[0].address), gptr(s[1].address));
        lit_set(s[0].address, s[1].address, u[7].address);
        if (trimming()) trim_lists(gptr(u[1].address), gptr(u[7].address), g_ld32(u[9].address), groups, s[0].address, s[1].address);
        if (passes_kind() == 1) lamps_tell(gptr(u[1].address), gptr(u[7].address), g_ld32(u[9].address), groups, gptr(s[1].address));
        break;
    }
    default: if (!compute_c(groups)) gpu_warn("a compute shader that isn't done yet, groups", groups[0] << 16 | groups[1]);
    }
}

static void command(const Cmd *r) {
    const uint32_t *d = r->d;
    switch (r->op) {
    case CMD_PROGRAM: {
        ProgramRef p;
        memcpy(&p, d, sizeof p);
        if (p.stages >> STAGE_COMPUTE & 1) st.compute = p; else st.program = p;
        break;
    }
    case CMD_BLEND: { BlendState b; memcpy(&b, d, sizeof b); if (!b.target) { st.blend = b; state_set = false; } break; }
    case CMD_CHANNEL_MASK:  st.channel_mask = d[0]; state_set = false; break;
    case CMD_COLOR:         memcpy(&st.color, d, sizeof st.color); state_set = false; break;
    case CMD_DEPTH_STENCIL: memcpy(&st.ds, d, sizeof st.ds); state_set = false; break;
    case CMD_POLYGON:       memcpy(&st.polygon, d, sizeof st.polygon); state_set = false; break;
    case CMD_VERTEX_ATTRIBS: st.nattribs = d[0] < 16 ? d[0] : 16; memcpy(st.attrib, d + 1, st.nattribs * 4); break;
    case CMD_VERTEX_STREAMS: memcpy(st.stream, d + 1, (d[0] < 16 ? d[0] : 16) * 8); break;
    case CMD_VERTEX_BUFFERS: for (uint32_t i = 0; i < d[1] && d[0] + i < 16; i++) memcpy(&st.vertex[d[0] + i], d + 2 + 2 * i, 8); break;
    case CMD_UNIFORM_BUFFERS: if (STAGE(d[0]) <= COMPUTE) for (uint32_t i = 0; i < d[2] && d[1] + i < 14; i++) memcpy(&st.uniform[STAGE(d[0])][d[1] + i], d + 3 + 2 * i, 8); break;
    case CMD_STORAGE_BUFFERS: if (STAGE(d[0]) <= COMPUTE) for (uint32_t i = 0; i < d[2] && d[1] + i < 16; i++) memcpy(&st.storage[STAGE(d[0])][d[1] + i], d + 3 + 2 * i, 8); break;
    case CMD_TEXTURES:        if (d[0] < 2) for (uint32_t i = 0; i < d[2] && d[1] + i < 32; i++) st.texture[d[0]][d[1] + i] = d[3 + i]; break;
    case CMD_TEXTURE_POOL: st.textures = gptr(d[0]); break;
    case CMD_SAMPLER_POOL: st.samplers = gptr(d[0]); break;
    case CMD_RENDER_TARGETS:
        memset(&st.targets, 0, sizeof st.targets);
        memcpy(&st.targets, d, (r->words - 1u) * 4);
        targets_set = false;
        break;
    case CMD_VIEWPORT:    memcpy(st.viewport, d, 16); state_set = false; break;
    case CMD_SCISSOR:     memcpy(st.scissor, d, 16); state_set = false; break;
    case CMD_DEPTH_RANGE: memcpy(st.depth_range, d, 8); state_set = false; break;
    case CMD_VALUE:
        state_set = false;
        switch (r->sub) {
        case VALUE_BLEND_COLOR: memcpy(st.blend_color, d, 16); break;
        case VALUE_STENCIL_REF:        for (int f = 0; f < 2; f++) if (d[0] >> f & 1) st.stencil_ref[f] = d[1]; break;
        case VALUE_STENCIL_MASK:       for (int f = 0; f < 2; f++) if (d[0] >> f & 1) st.stencil_mask[f] = d[1]; break;
        case VALUE_STENCIL_VALUE_MASK: for (int f = 0; f < 2; f++) if (d[0] >> f & 1) st.stencil_value_mask[f] = d[1]; break;
        case VALUE_PRIMITIVE_RESTART: st.restart = d[0] & 1; st.restart_index = d[1]; break;
        case VALUE_POLYGON_OFFSET: memcpy(st.polygon_offset, d, 12); break;
        case VALUE_ROW_STRIDE: st.row = d[0]; break;
        case VALUE_IMAGE_STRIDE: st.slice = d[0]; break;
        }
        break;
    case CMD_CLEAR_COLOR: if (d[0] == 0) clear(&st.targets.color[0], d + 2); else gpu_warn("clear of another target", d[0]); break;
    case CMD_CLEAR_DEPTH_STENCIL: {
        Image *h = image_find(st.targets.depth.texture, true);
        GX2DepthBuffer b;
        uint32_t what = d[1] ? GX2_CLEAR_FLAGS_DEPTH : 0;
        if (d[2] & d[3] & 255) { stencil_written |= d[2] & d[3] & 255; gpu_warn("the stencil is cleared to", d[2]); }
        if (h && what) copy_rewrites(h, h->shape.levels == 1 && h->surface.depth == 1);
        if (h && what) image_coarse(h);
        if (!h || !what || !image_depth(h, &st.targets.depth.view, &b)) break;
        float f;
        memcpy(&f, d, 4);
        GX2ClearDepthStencilEx(&b, f, 0, (GX2ClearFlags)what);
        gpu_state();
        image_written(h);
        break;
    }
    case CMD_CLEAR_TEXTURE: { ImageRef i; memcpy(&i, d, sizeof i); clear(&i.p, d + sizeof i / 4); break; }
    case CMD_DRAW: { DrawCall c; memcpy(&c, d, sizeof c); if (without.most && c.count > 3) c.count = 3; numbers(VERTEX); numbers(PIXEL); draw(&c); break; }
    case CMD_DISPATCH: numbers(COMPUTE); compute(d); gpu_changed(); break;
    case CMD_COPY_TEXTURE: { ImageRef i[2]; memcpy(i, d, sizeof i); copy(&i[0], &i[1], d[sizeof i / 4]); break; }
    case CMD_BUFFER_TO_TEXTURE: { ImageRef i; memcpy(&i, d + 1, sizeof i); Image *h = nlater || ncleared ? image_find(i.p.texture, false) : NULL; if (h) copy_rewrites(h, false); image_from_buffer(&i, d[0], st.row, st.slice); break; }
    case CMD_TEXTURE_TO_BUFFER: { ImageRef i; memcpy(&i, d + 1, sizeof i); Image *h = nlater || ncleared ? image_find(i.p.texture, false) : NULL; if (h) copy_wanted(h); image_to_buffer(&i, d[0], st.row); gpu_changed(); break; }
    case CMD_COPY_BUFFER:   GX2DrawDone(); gpu_now(d[0], d[2]); memmove(gptr(d[1]), gptr(d[0]), d[2]); gpu_changed(); break;
    case CMD_UPDATE_BUFFER: GX2DrawDone(); memcpy(gptr(d[0]), d + 2, d[1]); gpu_changed(); break;
    case CMD_CLEAR_BUFFER:  GX2DrawDone(); for (uint32_t i = 0; i + 4 <= d[1]; i += 4) g_st32(d[0] + i, d[2]); gpu_changed(); break;
    }
}
