/*
 * cmdbuf.c - NVNcommandBuffer: the game's drawing commands.
 *
 * The game records commands into command buffers and sends the finished lists to the queue, as often as it likes,
 * until it uses that command memory for a new list. We keep the commands as our own records (commands.h) in our own
 * memory. A list's handle is the game address where it starts; nothing is written there. Lists that start in memory
 * a newer list uses are forgotten: that is when the game itself has given them up.
 * Without ZLAU_DRAW=1 only the commands whose result the game looks at are kept: events, counters (the time the GPU
 * reached a point) and values written into its memory.
 *
 * The functions, their arguments and the memory callback follow ZLAA's cmdbuf.c (Copyright (c) 2026 timbo722, MIT:
 * see licenses/ZLAA-LICENSE); the way lists are kept is new in ZLAU:
 * Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
 */
#include "commands.h"
#include "recomp_runtime.h"
#include <stdio.h>
#include <stdlib.h>

int nvn_drawing;

/* ---- finished lists, found by the game address they start at ---- */

typedef struct List { struct List *next; uint32_t start, words, room, *cmds; int waiting; bool gone; } List;    /* waiting: to be carried out so many times */
#define BUCKETS 1024
static List *lists[BUCKETS];
static uint32_t live;
static struct { uint32_t room, *cmds; } spare[64];   /* memory of forgotten lists, for new ones */
static uint32_t spares;
static OsMutex lock = OS_MUTEX_INIT;
#define BUCKET(start) (((start) >> 3 ^ (start) >> 13) % BUCKETS)

static void give_up(List *l) {
    if (spares < 64) { spare[spares].room = l->room; spare[spares++].cmds = l->cmds; } else free(l->cmds);
    free(l);
}
static void forget(List **at) {
    List *l = *at;
    *at = l->next;
    live--;
    if (l->waiting) l->gone = true; else give_up(l);
}
/* the game's memory from..to-1 has a new list in it (locked) */
static void forget_lists(uint32_t from, uint32_t to) {
    if ((to - from) / 8 < BUCKETS) {
        for (uint32_t a = from; a < to; a += 8)
            for (List **p = &lists[BUCKET(a)]; *p; p = &(*p)->next) if ((*p)->start == a) { forget(p); break; }
    } else if (live) {
        for (int b = 0; b < BUCKETS; b++)
            for (List **p = &lists[b]; *p;) { if ((*p)->start - from < to - from) forget(p); else p = &(*p)->next; }
    }
}

/* ---- recording ---- */

static CommandBuffer *cmdbuf(uint64_t guest) { return gptr(guest); }
#define COST 8                                       /* bytes of the game's memory each record counts as */

/* Room for one more record. When the game's memory is full, its callback gives more: void callback(NVNcommandBuffer *,
 * event (0: out of command memory), size_t at least, void *data). It is game code and changes the registers. */
static void more_memory(CPU *c, CommandBuffer *cb) {
    for (int tries = 0; !cb->mem || cb->used + 2 * COST > cb->size; tries++) {
        if (!cb->callback || tries == 2) { fprintf(stderr, "nvn: out of command memory\n"); os_exit(1); }
        uint64_t saved[31];
        memcpy(saved, c->x, sizeof saved);
        c->x[0] = cb->self; c->x[1] = 0; c->x[2] = 2 * COST; c->x[3] = cb->callback_data;
        recomp_call_addr(c, cb->callback);
        memcpy(c->x, saved, sizeof saved);
    }
}
/* A new record with n words after its head. (cb: x0, the first argument of every command) */
static uint32_t *put(CPU *c, uint32_t op, uint32_t sub, uint32_t n) {
    CommandBuffer *cb = cmdbuf(ARG(0));
    if (!cb->mem || cb->used + 2 * COST > cb->size) more_memory(c, cb);
    cb->used += COST;
    if (cb->count + n + 1 > cb->room) {
        cb->room = (cb->room ? cb->room * 2 : 256) + n;
        uint32_t *m = realloc(cb->cmds, cb->room * 4);
        if (!m) { fprintf(stderr, "nvn: no memory for %u KiB of commands\n", (unsigned)(cb->room >> 8)); os_exit(1); }
        cb->cmds = m;
    }
    Cmd *r = (Cmd *)(cb->cmds + cb->count);
    r->op = (uint8_t)op; r->sub = (uint8_t)sub; r->words = (uint16_t)(n + 1);
    cb->count += n + 1;
    return r->d;
}

static void nvnCommandBufferInitialize(CPU *c) { *cmdbuf(ARG(0)) = (CommandBuffer){ .self = ARG(0) }; RET(1); }
static void nvnCommandBufferFinalize(CPU *c) {
    CommandBuffer *cb = cmdbuf(ARG(0));
    free(cb->cmds);
    cb->cmds = NULL;
    cb->count = cb->room = 0;
}

/* (cmd, pool, offset, size) */
static void nvnCommandBufferAddCommandMemory(CPU *c) {
    CommandBuffer *cb = cmdbuf(ARG(0));
    if (cb->recording && cb->mem && cb->used > cb->from) {   /* the list goes on elsewhere */
        os_lock(&lock);
        forget_lists((uint32_t)(cb->mem + cb->from), (uint32_t)(cb->mem + cb->used));
        os_unlock(&lock);
    }
    cb->mem = pool_address(ARG(1), ARG(2));
    cb->size = ARG(3);
    cb->used = cb->from = 0;
}
static void nvnCommandBufferAddControlMemory(CPU *c) { cmdbuf(ARG(0))->control_size = ARG(2); }
static void nvnCommandBufferGetCommandMemorySize(CPU *c) { RET(cmdbuf(ARG(0))->size); }
static void nvnCommandBufferGetCommandMemoryUsed(CPU *c) { RET(cmdbuf(ARG(0))->used); }
static void nvnCommandBufferGetCommandMemoryFree(CPU *c) { RET(cmdbuf(ARG(0))->size - cmdbuf(ARG(0))->used); }
static void nvnCommandBufferGetControlMemorySize(CPU *c) { RET(cmdbuf(ARG(0))->control_size); }
static void nvnCommandBufferGetControlMemoryFree(CPU *c) { RET(cmdbuf(ARG(0))->control_size); }
static void nvnCommandBufferSetMemoryCallback(CPU *c)     { cmdbuf(ARG(0))->callback = ARG(1); }
static void nvnCommandBufferGetMemoryCallback(CPU *c)     { RET(cmdbuf(ARG(0))->callback); }
static void nvnCommandBufferSetMemoryCallbackData(CPU *c) { cmdbuf(ARG(0))->callback_data = ARG(1); }
static void nvnCommandBufferGetMemoryCallbackData(CPU *c) { RET(cmdbuf(ARG(0))->callback_data); }

static void nvnCommandBufferBeginRecording(CPU *c) {
    CommandBuffer *cb = cmdbuf(ARG(0));
    if (!cb->mem || cb->used + 2 * COST > cb->size) more_memory(c, cb);
    cb->recording = 1;
    cb->count = 0;
    cb->from = cb->used;
    cb->start = cb->mem + cb->used;
    if (!cb->cmds) {
        os_lock(&lock);
        if (spares) { cb->room = spare[--spares].room; cb->cmds = spare[spares].cmds; }
        os_unlock(&lock);
    }
}
static void nvnCommandBufferEndRecording(CPU *c) {
    CommandBuffer *cb = cmdbuf(ARG(0));
    cb->recording = 0;
    if (!cb->count) { RET(1); return; }              /* (1: a list with nothing to do) */
    List *l = malloc(sizeof *l);
    if (!l) { fprintf(stderr, "nvn: out of memory\n"); os_exit(1); }
    *l = (List){ .start = (uint32_t)cb->start, .words = cb->count, .room = cb->room, .cmds = cb->cmds };
    os_lock(&lock);
    forget_lists((uint32_t)(cb->mem + cb->from), (uint32_t)(cb->mem + cb->used));
    if (cb->start != cb->mem + cb->from) forget_lists((uint32_t)cb->start, (uint32_t)cb->start + 8);
    l->next = lists[BUCKET(l->start)];
    lists[BUCKET(l->start)] = l;
    live++;
    os_unlock(&lock);
    cb->cmds = NULL;                                 /* (the list has them now) */
    cb->count = cb->room = 0;
    RET(l->start);
}
static void nvnCommandBufferIsRecording(CPU *c) { RET(cmdbuf(ARG(0))->recording); }

/* ---- for the game itself ---- */

/* (cmd, sync, condition, flags) */
static void nvnCommandBufferFenceSync(CPU *c) { uint32_t s = (uint32_t)ARG(1); put(c, CMD_SYNC, 0, 1)[0] = s; }
/* (cmd, event, mode, location, flags, u32 value) */
static void nvnCommandBufferSignalEvent(CPU *c) {
    uint32_t e = (uint32_t)ARG(1), mode = (uint32_t)ARG(2), v = (uint32_t)ARG(5), *d = put(c, CMD_EVENT, 0, 3);
    d[0] = e; d[1] = mode; d[2] = v;
}
/* (cmd, NVNcounterType, address) / (cmd, u32 value, address) */
static void nvnCommandBufferReportCounter(CPU *c) { uint32_t a = (uint32_t)ARG(2); if (a) put(c, CMD_COUNTER, 0, 1)[0] = a; }
static void nvnCommandBufferReportValue(CPU *c) {
    uint32_t v = (uint32_t)ARG(1), a = (uint32_t)ARG(2), *d;
    if (a) { d = put(c, CMD_REPORT_VALUE, 0, 2); d[0] = a; d[1] = v; }
}
/* (cmd, int count, const NVNcommandHandle *): run other lists from this one */
static void nvnCommandBufferCallCommands(CPU *c) {
    uint32_t n = (uint32_t)ARG(1), at = (uint32_t)ARG(2);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t handle = (uint32_t)g_ld64(at + 8 * i);
        if (handle > 1) put(c, CMD_CALL, 0, 1)[0] = handle;
    }
}
static void nvnCommandBufferCopyCommands(CPU *c) { nvnCommandBufferCallCommands(c); }

/* ---- for the picture ---- */

#define DRAWING if (!nvn_drawing) return
#define X(i) ((uint32_t)ARG(i))

/* (cmd, program, stage bits) */
static void nvnCommandBufferBindProgram(CPU *c) {
    DRAWING;
    const Program *p = gptr(ARG(1));
    ProgramRef r = { .stages = p->stages };
    int first = p->stages >> STAGE_COMPUTE & 1 ? STAGE_COMPUTE : STAGE_VERTEX;
    for (int i = 0; i < (first == STAGE_COMPUTE ? 1 : 2); i++) {
        r.code[i] = (uint32_t)p->code[first + i]; r.control[i] = (uint32_t)p->control[first + i]; r.hash[i] = p->hash[first + i];
    }
    memcpy(put(c, CMD_PROGRAM, 0, sizeof r / 4), &r, sizeof r);
}
/* (cmd, const state object *) */
static void state(CPU *c, uint32_t op, uint32_t size) {
    DRAWING;
    const void *s = gptr(ARG(1));
    memcpy(put(c, op, 0, (size + 3) / 4), s, size);
}
static void nvnCommandBufferBindBlendState(CPU *c)        { state(c, CMD_BLEND, sizeof(BlendState)); }
static void nvnCommandBufferBindChannelMaskState(CPU *c)  { state(c, CMD_CHANNEL_MASK, 4); }
static void nvnCommandBufferBindColorState(CPU *c)        { state(c, CMD_COLOR, sizeof(ColorState)); }
static void nvnCommandBufferBindDepthStencilState(CPU *c) { state(c, CMD_DEPTH_STENCIL, sizeof(DepthStencilState)); }
static void nvnCommandBufferBindMultisampleState(CPU *c)  { state(c, CMD_MULTISAMPLE, sizeof(MultisampleState)); }
static void nvnCommandBufferBindPolygonState(CPU *c)      { state(c, CMD_POLYGON, sizeof(PolygonState)); }
/* (cmd, int count, const state *) */
static void states(CPU *c, uint32_t op, uint32_t words) {
    DRAWING;
    uint32_t n = X(1), *d;
    const void *s = gptr(ARG(2));
    d = put(c, op, 0, 1 + n * words);
    d[0] = n;
    memcpy(d + 1, s, n * words * 4);
}
static void nvnCommandBufferBindVertexAttribState(CPU *c) { states(c, CMD_VERTEX_ATTRIBS, 1); }
static void nvnCommandBufferBindVertexStreamState(CPU *c) { states(c, CMD_VERTEX_STREAMS, 2); }

/* (cmd, [stage,] first, count, const NVNbufferRange * {u64 address, u64 size}) */
static void ranges(CPU *c, uint32_t op, int staged) {
    DRAWING;
    uint32_t stage = X(1), first = X(1 + staged), n = X(2 + staged), at = X(3 + staged), *d = put(c, op, 0, 2 + staged + 2 * n);
    if (staged) *d++ = stage;
    d[0] = first; d[1] = n;
    for (uint32_t i = 0; i < n; i++) { d[2 + 2 * i] = at ? g_ld32(at + 16 * i) : 0; d[3 + 2 * i] = at ? g_ld32(at + 16 * i + 8) : 0; }
}
/* (cmd, [stage,] index, address, size) */
static void range(CPU *c, uint32_t op, int staged) {
    DRAWING;
    uint32_t stage = X(1), first = X(1 + staged), a = X(2 + staged), size = X(3 + staged), *d = put(c, op, 0, 4 + staged);
    if (staged) *d++ = stage;
    d[0] = first; d[1] = 1; d[2] = a; d[3] = size;
}
static void nvnCommandBufferBindVertexBuffers(CPU *c)  { ranges(c, CMD_VERTEX_BUFFERS, 0); }
static void nvnCommandBufferBindUniformBuffers(CPU *c) { ranges(c, CMD_UNIFORM_BUFFERS, 1); }
static void nvnCommandBufferBindStorageBuffers(CPU *c) { ranges(c, CMD_STORAGE_BUFFERS, 1); }
static void nvnCommandBufferBindVertexBuffer(CPU *c)   { range(c, CMD_VERTEX_BUFFERS, 0); }
static void nvnCommandBufferBindUniformBuffer(CPU *c)  { range(c, CMD_UNIFORM_BUFFERS, 1); }
static void nvnCommandBufferBindStorageBuffer(CPU *c)  { range(c, CMD_STORAGE_BUFFERS, 1); }
/* (cmd, stage, first, count, const handle *) / (cmd, stage, index, handle) */
static void nvnCommandBufferBindTextures(CPU *c) {
    DRAWING;
    uint32_t stage = X(1), first = X(2), n = X(3), at = X(4), *d = put(c, CMD_TEXTURES, 0, 3 + n);
    d[0] = stage; d[1] = first; d[2] = n;
    for (uint32_t i = 0; i < n; i++) d[3 + i] = at ? g_ld32(at + 8 * i) : 0;
}
static void nvnCommandBufferBindTexture(CPU *c) {
    DRAWING;
    uint32_t stage = X(1), first = X(2), handle = X(3), *d = put(c, CMD_TEXTURES, 0, 4);
    d[0] = stage; d[1] = first; d[2] = 1; d[3] = handle;
}
static void nvnCommandBufferSetTexturePool(CPU *c) { DRAWING; uint32_t p = X(1); put(c, CMD_TEXTURE_POOL, 0, 1)[0] = p; }
static void nvnCommandBufferSetSamplerPool(CPU *c) { DRAWING; uint32_t p = X(1); put(c, CMD_SAMPLER_POOL, 0, 1)[0] = p; }

static PictureRef picture(uint32_t texture, uint32_t view) {
    PictureRef r = { .texture = texture };
    if (view) r.view = *(TextureView *)gptr(view);
    return r;
}
/* region: NVNcopyRegion * {int x, y, z, width, height, depth} */
static ImageRef image(uint32_t texture, uint32_t view, uint32_t region) {
    ImageRef r = { .p = picture(texture, view) };
    if (region) for (int i = 0; i < 3; i++) { r.at[i] = (int32_t)g_ld32(region + 4 * i); r.size[i] = (int32_t)g_ld32(region + 12 + 4 * i); }
    return r;
}
/* (cmd, int count, NVNtexture *const *colors, NVNtextureView *const *views, NVNtexture *depth, NVNtextureView *view) */
static void nvnCommandBufferSetRenderTargets(CPU *c) {
    DRAWING;
    RenderTargets t = { .count = X(1) < 8 ? X(1) : 8, .depth = picture(X(4), X(5)) };
    uint32_t colors = X(2), views = X(3);
    for (uint32_t i = 0; i < t.count; i++) t.color[i] = picture(colors ? g_ld32(colors + 8 * i) : 0, views ? g_ld32(views + 8 * i) : 0);
    uint32_t size = offsetof(RenderTargets, color) + t.count * sizeof(PictureRef);
    memcpy(put(c, CMD_RENDER_TARGETS, 0, size / 4), &t, size);
}

/* (cmd, first, count, const float/int *), and for one: (cmd, x, y, width, height). Only the first is ever used. */
static void rects(CPU *c, uint32_t op, uint32_t n) {
    DRAWING;
    uint32_t first = X(1), count = X(2), at = X(3), *d;
    if (first || !count) return;
    d = put(c, op, 0, n);
    for (uint32_t i = 0; i < n; i++) d[i] = g_ld32(at + 4 * i);
}
static void nvnCommandBufferSetViewports(CPU *c)   { rects(c, CMD_VIEWPORT, 4); }
static void nvnCommandBufferSetScissors(CPU *c)    { rects(c, CMD_SCISSOR, 4); }
static void nvnCommandBufferSetDepthRanges(CPU *c) { rects(c, CMD_DEPTH_RANGE, 2); }
static void nvnCommandBufferSetViewport(CPU *c) {
    DRAWING;
    float f[4] = { (float)(int32_t)X(1), (float)(int32_t)X(2), (float)(int32_t)X(3), (float)(int32_t)X(4) };
    memcpy(put(c, CMD_VIEWPORT, 0, 4), f, 16);
}
static void nvnCommandBufferSetScissor(CPU *c) {
    DRAWING;
    uint32_t v[4] = { X(1), X(2), X(3), X(4) };
    memcpy(put(c, CMD_SCISSOR, 0, 4), v, 16);
}
static void nvnCommandBufferSetDepthRange(CPU *c) {
    DRAWING;
    float f[2] = { ARGF(0), ARGF(1) };
    memcpy(put(c, CMD_DEPTH_RANGE, 0, 2), f, 8);
}

static void value(CPU *c, uint32_t which) {
    DRAWING;
    uint32_t a = X(1), b = X(2), *d = put(c, CMD_VALUE, which, 2);
    d[0] = a; d[1] = b;
}
static void nvnCommandBufferSetBlendColor(CPU *c) {
    DRAWING;
    uint32_t at = X(1), *d = put(c, CMD_VALUE, VALUE_BLEND_COLOR, 4);
    for (int i = 0; i < 4; i++) d[i] = g_ld32(at + 4 * i);
}
/* (cmd, faces: 1 front, 2 back, value) */
static void nvnCommandBufferSetStencilRef(CPU *c)       { value(c, VALUE_STENCIL_REF); }
static void nvnCommandBufferSetStencilMask(CPU *c)      { value(c, VALUE_STENCIL_MASK); }
static void nvnCommandBufferSetStencilValueMask(CPU *c) { value(c, VALUE_STENCIL_VALUE_MASK); }
/* (cmd, on, index) */
static void nvnCommandBufferSetPrimitiveRestart(CPU *c) { value(c, VALUE_PRIMITIVE_RESTART); }
static void nvnCommandBufferSetCopyRowStride(CPU *c)    { value(c, VALUE_ROW_STRIDE); }
static void nvnCommandBufferSetCopyImageStride(CPU *c)  { value(c, VALUE_IMAGE_STRIDE); }
/* (cmd, float factor, float units, float clamp) */
static void nvnCommandBufferSetPolygonOffsetClamp(CPU *c) {
    DRAWING;
    float f[3] = { ARGF(0), ARGF(1), ARGF(2) };
    memcpy(put(c, CMD_VALUE, VALUE_POLYGON_OFFSET, 3), f, 12);
}
static void nvnCommandBufferSetAlphaRef(CPU *c) { DRAWING; float f = ARGF(0); memcpy(put(c, CMD_VALUE, VALUE_ALPHA_REF, 1), &f, 4); }

/* (cmd, int index, const float *color, int channel mask) */
static void nvnCommandBufferClearColor(CPU *c) {
    DRAWING;
    uint32_t index = X(1), at = X(2), mask = X(3), *d = put(c, CMD_CLEAR_COLOR, 0, 6);
    d[0] = index; d[1] = mask;
    for (int i = 0; i < 4; i++) d[2 + i] = at ? g_ld32(at + 4 * i) : 0;
}
/* (cmd, float depth, bool depth mask, int stencil, int stencil mask) */
static void nvnCommandBufferClearDepthStencil(CPU *c) {
    DRAWING;
    float f = ARGF(0);
    uint32_t v[3] = { X(1) & 1, X(2), X(3) }, *d = put(c, CMD_CLEAR_DEPTH_STENCIL, 0, 4);
    memcpy(d, &f, 4);
    memcpy(d + 1, v, 12);
}
/* (cmd, texture, view, const NVNcopyRegion *, const float *color, int mask) */
static void nvnCommandBufferClearTexture(CPU *c) {
    DRAWING;
    ImageRef i = image(X(1), X(2), X(3));
    uint32_t at = X(4), mask = X(5), *d = put(c, CMD_CLEAR_TEXTURE, 0, sizeof i / 4 + 5);
    memcpy(d, &i, sizeof i);
    d += sizeof i / 4;
    for (int k = 0; k < 4; k++) d[k] = at ? g_ld32(at + 4 * k) : 0;
    d[4] = mask;
}
static void three(CPU *c, uint32_t op) {
    DRAWING;
    uint32_t v[3] = { X(1), X(2), X(3) };
    memcpy(put(c, op, 0, 3), v, 12);
}
static void nvnCommandBufferClearBuffer(CPU *c)        { three(c, CMD_CLEAR_BUFFER); }          /* (cmd, address, size, value) */
static void nvnCommandBufferDispatchCompute(CPU *c)    { three(c, CMD_DISPATCH); }              /* (cmd, x, y, z) */
static void nvnCommandBufferCopyBufferToBuffer(CPU *c) { three(c, CMD_COPY_BUFFER); }           /* (cmd, from, to, size, flags) */

static void draw(CPU *c, DrawCall r) { memcpy(put(c, CMD_DRAW, 0, sizeof r / 4), &r, sizeof r); }
/* (cmd, mode, first, count[, base instance, instances]) */
static void nvnCommandBufferDrawArrays(CPU *c)          { DRAWING; draw(c, (DrawCall){ X(1), 3, X(2), X(3), 0, 0, 0, 1 }); }
static void nvnCommandBufferDrawArraysInstanced(CPU *c) { DRAWING; draw(c, (DrawCall){ X(1), 3, X(2), X(3), 0, 0, X(4), X(5) }); }
/* (cmd, mode, index type, count, address of the indices[, base vertex[, base instance, instances]]) */
static void nvnCommandBufferDrawElements(CPU *c)           { DRAWING; draw(c, (DrawCall){ X(1), X(2), 0, X(3), X(4), 0, 0, 1 }); }
static void nvnCommandBufferDrawElementsBaseVertex(CPU *c) { DRAWING; draw(c, (DrawCall){ X(1), X(2), 0, X(3), X(4), X(5), 0, 1 }); }
static void nvnCommandBufferDrawElementsInstanced(CPU *c)  { DRAWING; draw(c, (DrawCall){ X(1), X(2), 0, X(3), X(4), X(5), X(6), X(7) }); }

/* (cmd, from address, texture, view, region, flags) / (cmd, texture, view, region, to address, flags) */
static void buffer_image(CPU *c, uint32_t op, uint32_t address, ImageRef i) {
    uint32_t *d = put(c, op, 0, 1 + sizeof i / 4);
    d[0] = address;
    memcpy(d + 1, &i, sizeof i);
}
static void nvnCommandBufferCopyBufferToTexture(CPU *c) { DRAWING; buffer_image(c, CMD_BUFFER_TO_TEXTURE, X(1), image(X(2), X(3), X(4))); }
static void nvnCommandBufferCopyTextureToBuffer(CPU *c) { DRAWING; buffer_image(c, CMD_TEXTURE_TO_BUFFER, X(4), image(X(1), X(2), X(3))); }
/* (cmd, from, view, region, to, view, region, flags) */
static void nvnCommandBufferCopyTextureToTexture(CPU *c) {
    DRAWING;
    ImageRef i[2] = { image(X(1), X(2), X(3)), image(X(4), X(5), X(6)) };
    uint32_t flags = X(7), *d = put(c, CMD_COPY_TEXTURE, 0, sizeof i / 4 + 1);
    memcpy(d, i, sizeof i);
    d[sizeof i / 4] = flags;
}
/* (cmd, buffer address, buffer size, offset, size, const void *data) */
static void nvnCommandBufferUpdateUniformBuffer(CPU *c) {
    DRAWING;
    uint32_t to = X(1) + X(3), size = X(4), *d;
    const void *from = gptr(ARG(5));
    d = put(c, CMD_UPDATE_BUFFER, 0, 2 + (size + 3) / 4);
    d[0] = to; d[1] = size;
    memcpy(d + 2, from, size);
}

/* Commands that change the picture and aren't done yet: the log says so when the game uses one. */
#define NOT_YET(name) static void name(CPU *c) { static int told; (void)c; if (nvn_drawing && !told++) fprintf(stderr, "nvn: not done yet: %s\n", #name); }
/* The same for switches: "off" is what they are anyway. */
#define NOT_YET_ON(name) static void name(CPU *c) { static int told; if (nvn_drawing && X(1) & 0xFF && !told++) fprintf(stderr, "nvn: not done yet, and switched on: %s\n", #name); }
NOT_YET(nvnCommandBufferBindImages)
NOT_YET(nvnCommandBufferBindSeparateTextures)
NOT_YET(nvnCommandBufferBindSeparateSamplers)
NOT_YET(nvnCommandBufferBindImage)
NOT_YET(nvnCommandBufferBindSeparateTexture)
NOT_YET(nvnCommandBufferBindSeparateSampler)
NOT_YET(nvnCommandBufferBindTransformFeedbackBuffers)
NOT_YET(nvnCommandBufferBindTransformFeedbackBuffer)
NOT_YET(nvnCommandBufferBeginTransformFeedback)
NOT_YET(nvnCommandBufferEndTransformFeedback)
NOT_YET(nvnCommandBufferPauseTransformFeedback)
NOT_YET(nvnCommandBufferResumeTransformFeedback)
NOT_YET_ON(nvnCommandBufferSetDepthBounds)
NOT_YET(nvnCommandBufferSetRenderEnable)
NOT_YET(nvnCommandBufferSetRenderEnableConditional)
NOT_YET_ON(nvnCommandBufferSetDepthClamp)
NOT_YET_ON(nvnCommandBufferSetRasterizerDiscard)
NOT_YET(nvnCommandBufferSetPatchSize)
NOT_YET(nvnCommandBufferSetInnerTessellationLevels)
NOT_YET(nvnCommandBufferSetOuterTessellationLevels)
NOT_YET(nvnCommandBufferSetViewportSwizzles)
NOT_YET(nvnCommandBufferSetProgramSubroutines)
NOT_YET(nvnCommandBufferBindCoverageModulationTable)
NOT_YET(nvnCommandBufferResolveDepthBuffer)
NOT_YET(nvnCommandBufferClearColori)
NOT_YET(nvnCommandBufferClearColorui)
NOT_YET(nvnCommandBufferClearTexturei)
NOT_YET(nvnCommandBufferClearTextureui)
NOT_YET(nvnCommandBufferDrawArraysIndirect)
NOT_YET(nvnCommandBufferDrawElementsIndirect)
NOT_YET(nvnCommandBufferMultiDrawArraysIndirectCount)
NOT_YET(nvnCommandBufferMultiDrawElementsIndirectCount)
NOT_YET(nvnCommandBufferDrawTransformFeedback)
NOT_YET(nvnCommandBufferDispatchComputeIndirect)
NOT_YET(nvnCommandBufferDownsample)
NOT_YET(nvnCommandBufferDownsampleTextureView)
NOT_YET(nvnCommandBufferTiledDownsample)
NOT_YET(nvnCommandBufferTiledDownsampleTextureView)

/* ---- carrying out ---- */

/* the list that starts there; it stays until done_with */
static List *list_at(uint32_t handle) {
    if (handle <= 1) return NULL;
    os_lock(&lock);
    List *l = lists[BUCKET(handle)];
    while (l && l->start != handle) l = l->next;
    if (l) l->waiting++;
    os_unlock(&lock);
    static int told;
    if (!l && !told++) fprintf(stderr, "nvn: no command list at %#x\n", (unsigned)handle);
    return l;
}
static void done_with(List *l) {
    os_lock(&lock);
    if (!--l->waiting && l->gone) give_up(l);
    os_unlock(&lock);
}
static void run(List *l, int depth) {
    if (!l) return;
    for (const uint32_t *w = l->cmds, *end = w + l->words; w < end;) {
        const Cmd *r = (const Cmd *)w;
        const uint32_t *d = r->d;
        w += r->words;
        switch (r->op) {
        case CMD_SYNC: if (!nvn_drawing) ((Sync *)gptr(d[0]))->signaled = 1; break;     /* (drawing: when it is sent, see syncs) */
        case CMD_EVENT: {
            uint64_t a = ((Event *)gptr(d[0]))->address;
            if (nvn_drawing) { gpu_later((uint32_t)a, d[2], d[1] == 1); break; }
            g_st32(a, d[1] == 1 ? g_ld32(a) + d[2] : d[2]);
            break;
        }
        case CMD_COUNTER: g_st64(d[0], 0); g_st64(d[0] + 8, nvn_gpu_ticks()); break;   /* {counter, time} */
        case CMD_REPORT_VALUE: if (nvn_drawing) gpu_later(d[0], d[1], false); else g_st32(d[0], d[1]); break;
        case CMD_CALL: if (depth < 8) run(list_at(d[0]), depth + 1); break;
        default: draw_command(r);
        }
    }
    done_with(l);
}
void nvn_run_list(void *list) { run(list, 0); }
/* The syncs in a list are for the work up to there: they get the number of the job it is part of */
static void syncs(const List *l, uint32_t job) {
    for (const uint32_t *w = l->cmds, *end = w + l->words; w < end; w += ((const Cmd *)w)->words)
        if (((const Cmd *)w)->op == CMD_SYNC) *(Sync *)gptr(((const Cmd *)w)->d[0]) = (Sync){ .signaled = 1, .serial = job };
}
void nvn_execute(uint64_t handle) {
    static OsMutex one = OS_MUTEX_INIT;              /* (one list at a time, as on one GPU) */
    os_lock(&one);
    List *l = list_at((uint32_t)handle);
    if (l && nvn_drawing) {
        l->waiting++;                                /* (for syncs: it may be carried out before) */
        syncs(l, gpu_execute(l));
        done_with(l);
    } else run(l, 0);
    os_unlock(&one);
}

const NvnEntry nvn_command_functions[] = {
    NVN_ENTRY(nvnCommandBufferInitialize),
    NVN_ENTRY(nvnCommandBufferFinalize),
    { "nvnCommandBufferSetDebugLabel", nvn_nothing },
    NVN_ENTRY(nvnCommandBufferAddCommandMemory),
    NVN_ENTRY(nvnCommandBufferAddControlMemory),
    NVN_ENTRY(nvnCommandBufferGetCommandMemorySize),
    NVN_ENTRY(nvnCommandBufferGetCommandMemoryUsed),
    NVN_ENTRY(nvnCommandBufferGetCommandMemoryFree),
    NVN_ENTRY(nvnCommandBufferGetControlMemorySize),
    { "nvnCommandBufferGetControlMemoryUsed", nvn_zero },
    NVN_ENTRY(nvnCommandBufferGetControlMemoryFree),
    NVN_ENTRY(nvnCommandBufferSetMemoryCallback),
    NVN_ENTRY(nvnCommandBufferGetMemoryCallback),
    NVN_ENTRY(nvnCommandBufferSetMemoryCallbackData),
    NVN_ENTRY(nvnCommandBufferGetMemoryCallbackData),
    { "nvnCommandBufferSetCommandMemoryCallbackEnabled", nvn_nothing },
    NVN_ENTRY(nvnCommandBufferBeginRecording),
    NVN_ENTRY(nvnCommandBufferEndRecording),
    NVN_ENTRY(nvnCommandBufferIsRecording),
    NVN_ENTRY(nvnCommandBufferBindProgram),
    NVN_ENTRY(nvnCommandBufferBindBlendState),
    NVN_ENTRY(nvnCommandBufferBindChannelMaskState),
    NVN_ENTRY(nvnCommandBufferBindColorState),
    NVN_ENTRY(nvnCommandBufferBindDepthStencilState),
    NVN_ENTRY(nvnCommandBufferBindMultisampleState),
    NVN_ENTRY(nvnCommandBufferBindPolygonState),
    NVN_ENTRY(nvnCommandBufferBindVertexAttribState),
    NVN_ENTRY(nvnCommandBufferBindVertexStreamState),
    NVN_ENTRY(nvnCommandBufferBindVertexBuffers),
    NVN_ENTRY(nvnCommandBufferBindUniformBuffers),
    NVN_ENTRY(nvnCommandBufferBindStorageBuffers),
    NVN_ENTRY(nvnCommandBufferBindVertexBuffer),
    NVN_ENTRY(nvnCommandBufferBindUniformBuffer),
    NVN_ENTRY(nvnCommandBufferBindStorageBuffer),
    NVN_ENTRY(nvnCommandBufferBindTextures),
    NVN_ENTRY(nvnCommandBufferBindImages),
    NVN_ENTRY(nvnCommandBufferBindSeparateTextures),
    NVN_ENTRY(nvnCommandBufferBindSeparateSamplers),
    NVN_ENTRY(nvnCommandBufferBindTexture),
    NVN_ENTRY(nvnCommandBufferBindImage),
    NVN_ENTRY(nvnCommandBufferBindSeparateTexture),
    NVN_ENTRY(nvnCommandBufferBindSeparateSampler),
    NVN_ENTRY(nvnCommandBufferBindTransformFeedbackBuffers),
    NVN_ENTRY(nvnCommandBufferBindTransformFeedbackBuffer),
    NVN_ENTRY(nvnCommandBufferBeginTransformFeedback),
    NVN_ENTRY(nvnCommandBufferEndTransformFeedback),
    NVN_ENTRY(nvnCommandBufferPauseTransformFeedback),
    NVN_ENTRY(nvnCommandBufferResumeTransformFeedback),
    NVN_ENTRY(nvnCommandBufferSetTexturePool),
    NVN_ENTRY(nvnCommandBufferSetSamplerPool),
    NVN_ENTRY(nvnCommandBufferSetRenderTargets),
    NVN_ENTRY(nvnCommandBufferSetViewports),
    NVN_ENTRY(nvnCommandBufferSetScissors),
    NVN_ENTRY(nvnCommandBufferSetDepthRanges),
    NVN_ENTRY(nvnCommandBufferSetViewport),
    NVN_ENTRY(nvnCommandBufferSetScissor),
    NVN_ENTRY(nvnCommandBufferSetDepthRange),
    NVN_ENTRY(nvnCommandBufferSetBlendColor),
    NVN_ENTRY(nvnCommandBufferSetStencilRef),
    NVN_ENTRY(nvnCommandBufferSetStencilMask),
    NVN_ENTRY(nvnCommandBufferSetStencilValueMask),
    NVN_ENTRY(nvnCommandBufferSetPrimitiveRestart),
    NVN_ENTRY(nvnCommandBufferSetAlphaRef),
    NVN_ENTRY(nvnCommandBufferSetDepthBounds),
    NVN_ENTRY(nvnCommandBufferSetPolygonOffsetClamp),
    { "nvnCommandBufferSetLineWidth", nvn_nothing },
    { "nvnCommandBufferSetPointSize", nvn_nothing },
    { "nvnCommandBufferSetSampleMask", nvn_nothing },
    NVN_ENTRY(nvnCommandBufferSetRenderEnable),
    NVN_ENTRY(nvnCommandBufferSetRenderEnableConditional),
    NVN_ENTRY(nvnCommandBufferSetDepthClamp),
    NVN_ENTRY(nvnCommandBufferSetRasterizerDiscard),
    { "nvnCommandBufferSetConservativeRasterEnable", nvn_nothing },
    { "nvnCommandBufferSetConservativeRasterDilate", nvn_nothing },
    { "nvnCommandBufferSetColorReductionEnable", nvn_nothing },
    { "nvnCommandBufferSetColorReductionThresholds", nvn_nothing },
    NVN_ENTRY(nvnCommandBufferSetPatchSize),
    NVN_ENTRY(nvnCommandBufferSetInnerTessellationLevels),
    NVN_ENTRY(nvnCommandBufferSetOuterTessellationLevels),
    NVN_ENTRY(nvnCommandBufferSetCopyRowStride),
    NVN_ENTRY(nvnCommandBufferSetCopyImageStride),
    { "nvnCommandBufferSetShaderScratchMemory", nvn_nothing },
    NVN_ENTRY(nvnCommandBufferSetViewportSwizzles),
    { "nvnCommandBufferSetSubpixelPrecisionBias", nvn_nothing },
    { "nvnCommandBufferSetStencilCullCriteria", nvn_nothing },
    { "nvnCommandBufferSetTiledCacheAction", nvn_nothing },
    { "nvnCommandBufferSetTiledCacheTileSize", nvn_nothing },
    NVN_ENTRY(nvnCommandBufferSetProgramSubroutines),
    NVN_ENTRY(nvnCommandBufferBindCoverageModulationTable),
    { "nvnCommandBufferDiscardDepthStencil", nvn_nothing },
    { "nvnCommandBufferSaveZCullData", nvn_nothing },
    { "nvnCommandBufferRestoreZCullData", nvn_nothing },
    NVN_ENTRY(nvnCommandBufferResolveDepthBuffer),
    { "nvnCommandBufferResetCounter", nvn_nothing },
    NVN_ENTRY(nvnCommandBufferClearColor),
    NVN_ENTRY(nvnCommandBufferClearColori),
    NVN_ENTRY(nvnCommandBufferClearColorui),
    NVN_ENTRY(nvnCommandBufferClearDepthStencil),
    NVN_ENTRY(nvnCommandBufferClearBuffer),
    { "nvnCommandBufferDiscardColor", nvn_nothing },
    NVN_ENTRY(nvnCommandBufferClearTexture),
    NVN_ENTRY(nvnCommandBufferClearTexturei),
    NVN_ENTRY(nvnCommandBufferClearTextureui),
    NVN_ENTRY(nvnCommandBufferDrawArrays),
    NVN_ENTRY(nvnCommandBufferDrawArraysInstanced),
    NVN_ENTRY(nvnCommandBufferDrawElements),
    NVN_ENTRY(nvnCommandBufferDrawElementsBaseVertex),
    NVN_ENTRY(nvnCommandBufferDrawElementsInstanced),
    NVN_ENTRY(nvnCommandBufferDrawArraysIndirect),
    NVN_ENTRY(nvnCommandBufferDrawElementsIndirect),
    NVN_ENTRY(nvnCommandBufferMultiDrawArraysIndirectCount),
    NVN_ENTRY(nvnCommandBufferMultiDrawElementsIndirectCount),
    NVN_ENTRY(nvnCommandBufferDrawTransformFeedback),
    NVN_ENTRY(nvnCommandBufferDispatchCompute),
    NVN_ENTRY(nvnCommandBufferDispatchComputeIndirect),
    NVN_ENTRY(nvnCommandBufferCopyBufferToBuffer),
    NVN_ENTRY(nvnCommandBufferCopyBufferToTexture),
    NVN_ENTRY(nvnCommandBufferCopyTextureToBuffer),
    NVN_ENTRY(nvnCommandBufferCopyTextureToTexture),
    NVN_ENTRY(nvnCommandBufferDownsample),
    NVN_ENTRY(nvnCommandBufferDownsampleTextureView),
    NVN_ENTRY(nvnCommandBufferTiledDownsample),
    NVN_ENTRY(nvnCommandBufferTiledDownsampleTextureView),
    NVN_ENTRY(nvnCommandBufferUpdateUniformBuffer),
    NVN_ENTRY(nvnCommandBufferFenceSync),
    { "nvnCommandBufferWaitSync", nvn_nothing },
    { "nvnCommandBufferBarrier", nvn_nothing },
    NVN_ENTRY(nvnCommandBufferSignalEvent),
    { "nvnCommandBufferWaitEvent", nvn_nothing },
    NVN_ENTRY(nvnCommandBufferReportCounter),
    NVN_ENTRY(nvnCommandBufferReportValue),
    NVN_ENTRY(nvnCommandBufferCallCommands),
    NVN_ENTRY(nvnCommandBufferCopyCommands),
    { "nvnCommandBufferInsertDebugMarker", nvn_nothing },
    { "nvnCommandBufferInsertDebugMarkerStatic", nvn_nothing },
    { "nvnCommandBufferInsertDebugMarkerDynamic", nvn_nothing },
    { "nvnCommandBufferPushDebugGroup", nvn_nothing },
    { "nvnCommandBufferPushDebugGroupStatic", nvn_nothing },
    { "nvnCommandBufferPushDebugGroupDynamic", nvn_nothing },
    { "nvnCommandBufferPopDebugGroup", nvn_nothing },
    { "nvnCommandBufferPopDebugGroupId", nvn_nothing },
    { NULL, NULL },
};
