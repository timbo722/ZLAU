// The converted shaders (zlau/shaders.pak on the SD card, made by tools/m6: about 17,000 pairs, so each is read when it is first needed), and the fetch shaders that read the vertices.
// (CREDITS.md says where the meaning of the pak's fields, the vertex formats and the care for front-facing come from.)
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "gpu_wiiu.h"
#include <coreinit/cache.h>
#include <gfd.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>

static struct {
    int file;
    const PakEntry *entries;
    uint32_t nentries, last;
    struct { uint32_t at, size; } *places;              // of the parts in the file
    uint32_t nparts;
    uint8_t **parts;                                    // the ones that are loaded; NONE: one that can't be
    Shader **loaded;                                    // one for each entry
} paks[12], *P = paks;                                  // (the others: only to compare, see two_draw and pass_why in draw_wiiu.c)
static uint8_t none[1];
#define NONE none
static uint32_t nloaded, bytes_loaded;
Shader shader_show, shader_show_depth, shader_movie;

static void *file(const char *name, uint32_t *size) {
    FILE *f = fopen(name, "rb");
    if (!f) { fprintf(stderr, "draw: no %s\n", name); return NULL; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *p = malloc((size_t)n);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); p = NULL; }
    fclose(f);
    *size = (uint32_t)n;
    return p;
}

static void facing(GX2PixelShader *s) {
    if (s->regs.spi_ps_in_control_1 & 0x100) {      // it asks which side of the triangle it sees: that comes in a register of its own
        uint32_t at = s->regs.spi_ps_in_control_1 >> 12 & 0x1F, need = at + 1, have = s->regs.spi_ps_in_control_0 & 0x3F;
        uint32_t *input = &s->regs.spi_ps_input_cntls[at], *count = &s->regs.num_spi_ps_input_cntl;
        if ((s->regs.sq_pgm_resources_ps & 0xFF) < need) s->regs.sq_pgm_resources_ps = (s->regs.sq_pgm_resources_ps & ~0xFFu) | need;
        if (gpu_console) {                              // the console wants that register counted as an input
            if (have < need) s->regs.spi_ps_in_control_0 = (s->regs.spi_ps_in_control_0 & ~0x3Fu) | need;
            if (*count < need) *count = need;
            if (*input == 0 || *input == 0x480) *input = 0x780;
        } else if (have == need && *count == need && (*input == 0x780 || *input == 0x480)) {     // Cemu doesn't
            s->regs.spi_ps_in_control_0 = (s->regs.spi_ps_in_control_0 & ~0x3Fu) | at;
            *count = at;
            *input = 0;
        }
    }
}
// Our own three come as the compiler wrote them
static bool load(Shader *s, const uint8_t *gsh) {
    uint32_t vh = GFDGetVertexShaderHeaderSize(0, gsh), vp = GFDGetVertexShaderProgramSize(0, gsh);
    uint32_t ph = GFDGetPixelShaderHeaderSize(0, gsh), pp = GFDGetPixelShaderProgramSize(0, gsh);
    if (!vh || !vp || !ph || !pp) return false;
    s->vs = gpu_alloc(vh, 64);
    s->ps = gpu_alloc(ph, 64);
    void *v = gpu_alloc(vp, GX2_SHADER_PROGRAM_ALIGNMENT), *p = gpu_alloc(pp, GX2_SHADER_PROGRAM_ALIGNMENT);
    if (!s->vs || !s->ps || !v || !p || !GFDGetVertexShader(s->vs, v, 0, gsh) || !GFDGetPixelShader(s->ps, p, 0, gsh)) return false;
    s->vs->mode = s->ps->mode = GX2_SHADER_MODE_UNIFORM_BLOCK;
    static const uint16_t unknown[16];
    s->vs_block_size = s->ps_block_size = unknown;
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, s->vs->program, s->vs->size);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, s->ps->program, s->ps->size);
    return true;
}

static bool part(void *to, uint32_t at, size_t size) {  // of shaders.pak
    if (lseek(P->file, (off_t)at, SEEK_SET) < 0) return false;
    for (uint8_t *p = to; size;) {
        ssize_t got = read(P->file, p, size);
        if (got <= 0) return false;
        p += got; size -= (size_t)got;
    }
    return true;
}
// One of the game's shaders, as tools/m6/pak.py wrote it (what is where in it is explained there)
static uint8_t *load_part(uint32_t n, bool pixel) {
    if (n >= P->nparts) return NULL;
    if (P->parts[n]) return P->parts[n] == NONE ? NULL : P->parts[n];
    OSTime from = OSGetTime();
    uint32_t size = P->places[n].size;
    uint8_t *p = gpu_alloc(UP(size, 64), GX2_SHADER_PROGRAM_ALIGNMENT);
    if (!p || !part(p, P->places[n].at, size)) { fprintf(stderr, "draw: shader %u can't be loaded, %u bytes\n", (unsigned)n, (unsigned)size); P->parts[n] = NONE; return NULL; }
    if (pixel) {
        GX2PixelShader *s = (GX2PixelShader *)(p + 0x20);
        s->program = p + 0x200;
        s->loopVars = (void *)(p + 0x158);
        facing(s);
    } else {
        GX2VertexShader *s = (GX2VertexShader *)(p + 0x20);
        s->program = p + 0x200;
        s->loopVars = (void *)(p + 0x158);
    }
    DCFlushRange(p, size);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, p + 0x200, size - 0x200);
    loads_part(size, from);
    nloaded++; bytes_loaded += size;
    return P->parts[n] = p;
}
static bool open_pak(const char *name);
bool shaders_init(void) {
    uint32_t n;
    uint8_t *a = file("fs:/vol/content/show_color.gsh", &n), *b = file("fs:/vol/content/show_depth.gsh", &n), *m = file("fs:/vol/content/show_movie.gsh", &n);
    if (!a || !b || !m || !load(&shader_show, a) || !load(&shader_show_depth, b) || !load(&shader_movie, m)) { fprintf(stderr, "draw: our own shaders don't load\n"); return false; }
    free(a); free(b); free(m);
    const char *name = getenv("ZLAU_PAK") ? getenv("ZLAU_PAK") : "fs:/vol/external01/zlau/shaders.pak";       // (ZLAU_PAK: another one, for tests)
    if (getenv("ZLAU_TWO")) { P = &paks[1]; bool ok = open_pak(getenv("ZLAU_TWO")); P = paks; if (!ok) return false; }
    char race[200];                                     // ZLAU_RACE=folder/,name,name...: small ones, to be timed against ours by pass_why
    snprintf(race, sizeof race, "%s", getenv("ZLAU_RACE") ? getenv("ZLAU_RACE") : "");
    char *next = strchr(race, ',');
    if (next) *next++ = 0;
    for (int k = 2; next && *next && k < 12; k++) {
        char path[260], *it = next;
        next = strchr(it, ',');
        if (next) *next++ = 0;
        snprintf(path, sizeof path, "%s%s.pak", race, it);
        P = &paks[k];
        if (!open_pak(path)) P->entries = NULL;
    }
    P = paks;
    return open_pak(name);
}
static bool open_pak(const char *name) {
    uint32_t n;
    P->file = open(name, O_RDONLY);
    if (P->file < 0) P->file = open(name = "fs:/vol/content/shaders.pak", O_RDONLY);
    if (P->file < 0) { fprintf(stderr, "draw: no shaders.pak\n"); return false; }
    static uint32_t h[8];                               // see tools/m6/pak.py
    if (!part(h, 0, sizeof h) || h[0] != 0x5A534844 || h[1] != 4 || h[3] != sizeof(PakEntry) || h[6] != (uint32_t)lseek(P->file, 0, SEEK_END)) {
        fprintf(stderr, "draw: %s isn't right\n", name);
        return false;
    }
    P->nentries = h[2];
    PakEntry *all = malloc(P->nentries * sizeof *all);
    P->nparts = h[4];
    P->places = malloc(P->nparts * sizeof *P->places);
    P->parts = calloc(P->nparts, sizeof *P->parts);
    if (!all || !P->places || !P->parts || !part(all, 32, P->nentries * sizeof *all) || !part(P->places, h[5], P->nparts * sizeof *P->places)) { fprintf(stderr, "draw: the list in %s can't be read\n", name); return false; }
    P->entries = all; n = h[6];
    P->loaded = calloc(P->nentries, sizeof *P->loaded);
    printf("draw: %s: %u shader pairs, %u KiB\n", name, (unsigned)P->nentries, (unsigned)(n >> 10));
    return P->loaded != NULL;
}

void shaders_report(void) {
    static uint32_t told;
    if (told != nloaded) printf("draw: %u shaders loaded, %u KiB\n", (unsigned)nloaded, (unsigned)(bytes_loaded >> 10));
    told = nloaded;
}

Shader *shader_find(uint64_t vs, uint64_t ps) {
    uint32_t i = P->last;
    if (P->entries[i].vs_hash != vs || P->entries[i].fs_hash != ps) {
        uint32_t lo = 0, hi = P->nentries;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            const PakEntry *e = &P->entries[mid];
            if (e->vs_hash < vs || (e->vs_hash == vs && e->fs_hash < ps)) lo = mid + 1; else hi = mid;
        }
        i = lo;
        if (i == P->nentries || P->entries[i].vs_hash != vs || P->entries[i].fs_hash != ps) return NULL;
        P->last = i;
    }
    Shader *s = P->loaded[i];
    if (!s) {
        s = P->loaded[i] = calloc(1, sizeof *s);
        if (!s) return NULL;
        s->e = &P->entries[i];
        uint8_t *v = load_part(P->entries[i].vs, false), *p = load_part(P->entries[i].ps, true);
        if (v && p) {
            s->vs = (GX2VertexShader *)(v + 0x20); s->vs_block_size = (const uint16_t *)v;
            s->ps = (GX2PixelShader *)(p + 0x20); s->ps_block_size = (const uint16_t *)p;
        }
    }
    return s->vs ? s : NULL;
}
Shader *shader_sun(Shader *s) {
    static int on = -1;                                 // ZLAU_SUN=0: never (with ZLAU_TWO and the same file, the other side never does, so that the two are compared)
    if (on < 0) on = !getenv("ZLAU_SUN") || atoi(getenv("ZLAU_SUN"));
    if (!on || P != paks || s->e->sun == ~0u) return s;
    if (!s->sun) {
        uint8_t *p = load_part(s->e->sun, true);
        s->sun = p ? malloc(sizeof *s) : NULL;
        if (!s->sun) return s;
        *s->sun = *s;
        s->sun->ps = (GX2PixelShader *)(p + 0x20); s->sun->ps_block_size = (const uint16_t *)p;
    }
    return s->sun;
}
bool shaders_side(int k) { if (k < 0 || k >= 12 || !paks[k].entries) return false; P = &paks[k]; return true; }
bool shader_same(const Shader *a, const Shader *b) {
    return a->ps->size == b->ps->size && a->vs->size == b->vs->size && !memcmp(a->ps->program, b->ps->program, a->ps->size) && !memcmp(a->vs->program, b->vs->program, a->vs->size);
}

// ---- vertices

enum { INT = GX2_ATTRIB_FLAG_INTEGER, SIG = GX2_ATTRIB_FLAG_SIGNED, SCA = GX2_ATTRIB_FLAG_SCALED };
#define X___ SEL_MASK(0, 4, 4, 5)
#define XY__ SEL_MASK(0, 1, 4, 5)
#define XYZ_ SEL_MASK(0, 1, 2, 5)
#define XYZW SEL_MASK(0, 1, 2, 3)
// The game's vertex formats: ours, which of the values are there, and how big the numbers are that Cemu wants the other way round (0: none)
static const struct { uint16_t type; uint8_t swap; uint32_t mask; } formats[] = {
    [0x01] = { GX2_ATTRIB_TYPE_8, 0, X___ }, [0x03] = { INT | GX2_ATTRIB_TYPE_8, 0, X___ },
    [0x07] = { SIG | GX2_ATTRIB_TYPE_16_16, 0, X___ }, [0x0A] = { SCA | GX2_ATTRIB_TYPE_32_FLOAT, 4, X___ },
    [0x0B] = { INT | GX2_ATTRIB_TYPE_32, 0, X___ },
    [0x0D] = { GX2_ATTRIB_TYPE_8_8, 0, XY__ }, [0x0E] = { SIG | GX2_ATTRIB_TYPE_8_8, 0, XY__ }, [0x0F] = { INT | GX2_ATTRIB_TYPE_8_8, 0, XY__ },
    [0x11] = { SCA | GX2_ATTRIB_TYPE_16_16_FLOAT, 0, XY__ }, [0x12] = { GX2_ATTRIB_TYPE_16_16, 2, XY__ },
    [0x13] = { SIG | GX2_ATTRIB_TYPE_16_16, 0, XY__ }, [0x14] = { INT | GX2_ATTRIB_TYPE_16_16, 2, XY__ },
    [0x16] = { SCA | GX2_ATTRIB_TYPE_32_32_FLOAT, 0, XY__ }, [0x22] = { SCA | GX2_ATTRIB_TYPE_32_32_32_FLOAT, 0, XYZ_ },
    [0x25] = { GX2_ATTRIB_TYPE_8_8_8_8, 0, XYZW }, [0x26] = { SIG | GX2_ATTRIB_TYPE_8_8_8_8, 0, XYZW },
    [0x27] = { INT | GX2_ATTRIB_TYPE_8_8_8_8, 0, XYZW }, [0x28] = { INT | SIG | GX2_ATTRIB_TYPE_8_8_8_8, 0, XYZW },
    [0x29] = { SCA | GX2_ATTRIB_TYPE_16_16_16_16_FLOAT, 0, XYZW }, [0x2A] = { GX2_ATTRIB_TYPE_16_16_16_16, 2, XYZW },
    [0x2B] = { SIG | GX2_ATTRIB_TYPE_16_16_16_16, 0, XYZW }, [0x2C] = { INT | GX2_ATTRIB_TYPE_16_16_16_16, 2, XYZW },
    [0x2E] = { SCA | GX2_ATTRIB_TYPE_32_32_32_32_FLOAT, 0, XYZW },
    [0x3D] = { GX2_ATTRIB_TYPE_10_10_10_2, 0, XYZW }, [0x3F] = { SCA | GX2_ATTRIB_TYPE_10_11_11_FLOAT, 0, XYZ_ },
    [0x69] = { SIG | GX2_ATTRIB_TYPE_10_10_10_2, 4, XYZW },
};

static bool make(Fetch *f, const GX2AttribStream *a, uint32_t n) {
    uint32_t size = GX2CalcFetchShaderSizeEx(n, GX2_FETCH_SHADER_TESSELLATION_NONE, GX2_TESSELLATION_MODE_DISCRETE);
    void *p = gpu_alloc(size, GX2_SHADER_PROGRAM_ALIGNMENT);
    if (!p) return false;
    GX2InitFetchShaderEx(&f->fetch, p, n, a, GX2_FETCH_SHADER_TESSELLATION_NONE, GX2_TESSELLATION_MODE_DISCRETE);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, p, size);
    return true;
}

const Fetch *fetch_find(const VertexAttribState *a, uint32_t n, const VertexStreamState *streams, uint32_t used) {
    static Fetch *all[1024];
    uint32_t key[36], nkey = 0, hash = 2166136261u;
    key[nkey++] = used;
    for (uint32_t i = 0; i < 16; i++)                   // what the shader reads: format, stream, offset, how often it advances
        if (used >> i & 1) {
            key[nkey] = 0;
            if (i < n) memcpy(&key[nkey], &a[i], 4);
            nkey++;
            key[nkey++] = i < n && a[i].stream < 16 ? streams[a[i].stream].divisor : 0;
        }
    for (uint32_t i = 0; i < nkey; i++) hash = (hash ^ key[i]) * 16777619u;
    hash ^= hash >> 15;
    uint32_t at = hash % 1024;
    for (uint32_t k = 0; k < 1024; k++, at = (at + 1) % 1024) {
        Fetch *f = all[at];
        if (f && f->nkey == nkey && !memcmp(f->key, key, nkey * 4)) return f;
        if (f) continue;
        f = calloc(1, sizeof *f);
        if (!f) return NULL;
        memcpy(f->key, key, nkey * 4);
        f->nkey = nkey;
        GX2AttribStream s[17];
        uint32_t count = 0, missing = 0, some = 0;
        memset(s, 0, sizeof s);
        for (uint32_t i = 0; i < 16; i++) {
            if (!(used >> i & 1)) continue;
            uint32_t format = i < n ? a[i].format : 0;
            if (!format) { missing |= 1u << i; continue; }
            if (format >= sizeof formats / sizeof *formats || !formats[format].mask) { gpu_warn("vertex format", format); missing |= 1u << i; continue; }
            some = a[i].stream;
            f->streams |= 1u << a[i].stream;
            uint32_t swap = gpu_console ? 0 : formats[format].swap, divisor = streams[a[i].stream].divisor;
            s[count++] = (GX2AttribStream){ .location = i, .buffer = a[i].stream, .offset = a[i].offset, .format = (GX2AttribFormat)formats[format].type,
                .type = divisor ? GX2_ATTRIB_INDEX_PER_INSTANCE : GX2_ATTRIB_INDEX_PER_VERTEX, .aluDivisor = divisor, .mask = formats[format].mask,
                .endianSwap = swap == 4 ? GX2_ENDIAN_SWAP_8_IN_32 : swap == 2 ? GX2_ENDIAN_SWAP_8_IN_16 : GX2_ENDIAN_SWAP_NONE };
            if (swap) f->swap[f->nswap++] = (SwapField){ (uint8_t)a[i].stream, (uint8_t)swap, (uint16_t)a[i].offset, nvn_format(format)->bytes };
        }
        for (uint32_t i = 0; i < 16; i++)               // values the game doesn't give read as 0, 0, 0, 1
            if (missing >> i & 1) s[count++] = (GX2AttribStream){ .location = i, .buffer = some, .format = GX2_ATTRIB_FORMAT_UNORM_8, .mask = SEL_MASK(4, 4, 4, 5) };
        if (!count) s[count++] = (GX2AttribStream){ .format = GX2_ATTRIB_FORMAT_UNORM_8, .mask = SEL_MASK(4, 4, 4, 5) };
        if (!make(f, s, count)) { free(f); return NULL; }
        return all[at] = f;
    }
    return NULL;
}

const GX2FetchShader *fetch_show(void) {                // for our own shaders: place and texture place, 4 floats of ours
    static Fetch f;
    if (!f.fetch.program) {
        GX2AttribStream s = { .format = GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32, .mask = XYZW, .endianSwap = GX2_ENDIAN_SWAP_DEFAULT };
        if (!make(&f, &s, 1)) return NULL;
    }
    return &f.fetch;
}
