// The PC build draws nothing. With ZLAU_DRAW=1 it counts what would be drawn: ZLAU_PAIRS=<file> gets one line per pair of
// shaders, vertex formats and targets, so that it can be compared with ZLAA.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "commands.h"
#include <stdio.h>
#include <stdlib.h>

static ProgramRef graphics, compute;
static uint32_t attribs[32], nattribs, targets[9], ntargets, copies[CMD_UPDATE_BUFFER + 1];
static struct { uint64_t h[2], n; uint32_t compute, attribs[32], nattribs, targets[9], ntargets; } pairs[4096];
static int npairs;

static void count(bool cs) {
    const ProgramRef *p = cs ? &compute : &graphics;
    uint32_t na = cs ? 0 : nattribs, nt = cs ? 0 : ntargets;
    int k = 0;
    while (k < npairs && !(pairs[k].h[0] == p->hash[0] && pairs[k].h[1] == p->hash[1] && pairs[k].nattribs == na && pairs[k].ntargets == nt
                           && !memcmp(pairs[k].attribs, attribs, 4 * na) && !memcmp(pairs[k].targets, targets, 4 * nt))) k++;
    if (k == npairs) {
        if (npairs == 4096) return;
        npairs++;
        pairs[k].h[0] = p->hash[0]; pairs[k].h[1] = p->hash[1];
        pairs[k].compute = cs; pairs[k].nattribs = na; pairs[k].ntargets = nt;
        memcpy(pairs[k].attribs, attribs, 4 * na); memcpy(pairs[k].targets, targets, 4 * nt);
    }
    pairs[k].n++;
}
static uint32_t format(const PictureRef *p) { return p->texture ? p->view.set & VIEW_FORMAT ? p->view.format : ((Texture *)gptr(p->texture))->d.format : 0; }

void draw_command(const Cmd *r) {
    const uint32_t *d = r->d;
    copies[r->op]++;
    switch (r->op) {
    case CMD_PROGRAM: {
        ProgramRef p;
        memcpy(&p, d, sizeof p);
        if (p.stages & 1u << STAGE_COMPUTE) compute = p; else graphics = p;
        break;
    }
    case CMD_VERTEX_ATTRIBS:
        nattribs = d[0];
        for (uint32_t i = 0; i < d[0]; i++) attribs[i] = ((const VertexAttribState *)(d + 1))[i].format;
        break;
    case CMD_RENDER_TARGETS: {
        const RenderTargets *t = (const void *)d;
        for (uint32_t i = 0; i < t->count; i++) targets[i] = format(&t->color[i]);
        targets[t->count] = format(&t->depth);
        ntargets = t->count + 1;
        break;
    }
    case CMD_DRAW: count(false); break;
    case CMD_DISPATCH: count(true); break;
    }
}
uint32_t gpu_execute(void *list) { nvn_run_list(list); return 0; }
uint32_t gpu_lined_up(void) { return 0; }
void gpu_wait(uint32_t job) { (void)job; }
void gpu_wait_job(uint32_t job) { (void)job; }
void gpu_finish(void) { }
bool gpu_done(uint32_t job) { (void)job; return true; }
void gpu_later(uint32_t address, uint32_t value, bool add) { g_st32(address, add ? g_ld32(address) + value : value); }
void gpu_present(const Window *w, uint32_t texture) {
    (void)w; (void)texture;
    const char *file = getenv("ZLAU_PAIRS");
    if (!file || nvn_frame_count() % 100) return;
    FILE *f = fopen(file, "w");
    if (!f) return;
    for (int k = 0; k < npairs; k++) {
        fprintf(f, "%c %016llx %016llx %llu a", pairs[k].compute ? 'C' : 'G', (unsigned long long)pairs[k].h[0], (unsigned long long)pairs[k].h[1], (unsigned long long)pairs[k].n);
        for (uint32_t i = 0; i < pairs[k].nattribs; i++) fprintf(f, "%s%u", i ? "," : "", (unsigned)pairs[k].attribs[i]);
        fprintf(f, " r");
        for (uint32_t i = 0; i < pairs[k].ntargets; i++) fprintf(f, "%s%u", i ? "," : "", (unsigned)pairs[k].targets[i]);
        fputc('\n', f);
    }
    fprintf(f, "# after frame %u, commands by kind:", (unsigned)nvn_frame_count());
    for (int i = 0; i <= CMD_UPDATE_BUFFER; i++) if (copies[i]) fprintf(f, " %d:%u", i, (unsigned)copies[i]);
    fputc('\n', f);
    fclose(f);
}
void gpu_texels_written(uint32_t texture) { (void)texture; }
void gpu_letters_written(uint32_t sheet) { (void)sheet; }
void gpu_pool_gone(uint32_t from, uint32_t size) { (void)from; (void)size; }
