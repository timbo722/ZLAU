// The game's textures as the Wii U's GPU wants them. The game keeps them in its own memory, in the Switch's order; each one drawn with
// gets a copy in small tiles (what the CPU made) or in the GPU's own order (what the GPU draws into).
// When a copy is made, checked and given up follows ZLAA's image.c (Copyright (c) 2026 timbo722, MIT: see licenses/ZLAA-LICENSE).
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "astc.h"
#include "../movie_wiiu.h"
#include "gpu_wiiu.h"
#include "../main_wiiu.h"
#include "../steps.h"
#include "guest_memory.h"
#include "posix.h"
#include "tiles.h"
#include "timing.h"
#include <coreinit/cache.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { S0 = GX2_SQ_SEL_0, S1 = GX2_SQ_SEL_1 };
typedef struct { uint16_t gx2; uint8_t swizzle; } Format;       // swizzle: 1 = no alpha there (reads as 1), 2 = blue comes first,
                                                                // 4 = only red, 5 = only red and green (the others read as 0, alpha as 1). The chip has to be told all of that
static bool is_astc(uint32_t f) { return f >= 0x79 && f <= 0x94; }       // (no such thing on this GPU: decoded when it is filled)
static Format format_of(uint32_t f) {
    // Depth with 24 bits becomes 32-bit floats. The chip keeps 24-bit depth apart from the stencil inside each 8x8 block: 64 bytes of stencil, then 64 times
    // 3 bytes of depth. A shader reads four bytes at a time straight through that, and gets nonsense (dark dots in every shadow; Cemu doesn't show it).
    // Floats lie there as they are read. That leaves no stencil: draw_wiiu.c says so if the game wants one.
    static const Format t[0x9C] = {
        [0x01] = { 0x01, 4 }, [0x02] = { 0x201, 4 }, [0x03] = { 0x101, 4 }, [0x05] = { 0x806, 4 }, [0x06] = { 0x05, 4 }, [0x0A] = { 0x80E, 4 },
        [0x0D] = { 0x07, 5 }, [0x0E] = { 0x207, 5 }, [0x11] = { 0x810, 5 }, [0x12] = { 0x0F, 5 }, [0x13] = { 0x20F, 5 }, [0x16] = { 0x81E, 5 },
        [0x25] = { 0x1A }, [0x26] = { 0x21A }, [0x27] = { 0x11A }, [0x29] = { 0x820 }, [0x2A] = { 0x1F }, [0x2E] = { 0x823 },
        [0x32] = { 0x05 }, [0x33] = { 0x80E }, [0x34] = { 0x80E }, [0x35] = { 0x80E },
        [0x37] = { 0x41A, 1 }, [0x38] = { 0x41A }, [0x39] = { 0x0B }, [0x3B] = { 0x0A }, [0x3C] = { 0x08, 1 }, [0x3D] = { 0x19 }, [0x3F] = { 0x816, 1 },
        [0x41] = { 0x31, 1 }, [0x42] = { 0x31 }, [0x43] = { 0x32 }, [0x44] = { 0x33 }, [0x45] = { 0x431, 1 }, [0x46] = { 0x431 }, [0x47] = { 0x432 },
        [0x48] = { 0x433 }, [0x49] = { 0x34, 4 }, [0x4A] = { 0x234, 4 }, [0x4B] = { 0x35, 5 }, [0x4C] = { 0x235, 5 },
        [0x6D] = { 0x1A, 1 }, [0x98] = { 0x1A, 3 }, [0x99] = { 0x1A, 2 }, [0x9A] = { 0x41A, 3 }, [0x9B] = { 0x41A, 2 },
    };
    if (f < 0x9C && t[f].gx2) return t[f];
    if (is_astc(f)) return (Format){ f >= 0x87 ? 0x41A : 0x1A, 0 };
    gpu_warn("texture format", f);
    return (Format){ 0x1A, 0 };
}

#define BUCKETS 1024
static Image *images[BUCKETS];
static uint32_t nimages, image_bytes, uploads, card_n, card_bytes;     // (card: read from the SD card, see from_card)
typedef struct ImageView { struct ImageView *next; TextureView v; uint8_t swizzle[4]; bool unorm; GX2Texture t; } ImageView;
#define BUCKET(a) (((a) >> 9 ^ (a) >> 19) % BUCKETS)

static bool same(const TexDesc *a, const TexDesc *b) {
    return a->width == b->width && a->height == b->height && a->depth == b->depth && a->levels == b->levels && a->format == b->format
        && a->target == b->target && a->samples == b->samples && a->flags == b->flags && a->stride == b->stride && a->block_height_log2 == b->block_height_log2;
}

static uint32_t unpacked, unpacked_pixels;
static int loads_on(void);
static void ahead_wait(Image *h);
static void ahead_leaves(Image *h);
static bool ahead_drop(uint32_t quiet);
static void destroy(Image **at) {
    Image *h = *at;
    if (h->target || h->bytes > 1u << 20) dark_note("given up: %ux%u, format %x, at %08x, unused for %u, memory %08x to %08x", (unsigned)h->desc.width, (unsigned)h->desc.height, (unsigned)h->desc.format, (unsigned)h->address, (unsigned)(gpu_frame - h->used_frame), (unsigned)h->surface.image, (unsigned)h->surface.image + (unsigned)h->bytes);
    if (h->loading) ahead_wait(h);
    if (h->ahead) ahead_leaves(h);
    if (h->early && loads_on() && h->bytes > 512 << 10) printf("loads: [%d] a big one that was loaded early is given up, at %08x, not used for %u pictures\n", (int)gpu_frame - 1000, (unsigned)h->address, (unsigned)(gpu_frame - h->used_frame));
    copy_gone(h);
    *at = h->next;
    for (ImageView *v = h->views, *n; v; v = n) { n = v->next; free(v); }
    if (h->twin) { h->twin->holds = true; h->twin->twin = NULL; h->twin = NULL; } else gpu_free(h->surface.image);
    if (h->coarse) gpu_free(h->coarse);
    image_bytes -= h->bytes;
    nimages--;
    free(h);
}
// Something newer has been drawn at the same place in the game's memory since: nobody can want the old picture any more.
static bool drawn_over(const Image *h) {
    for (int b = 0; b < BUCKETS; b++)
        for (const Image *g = images[b]; g; g = g->next)
            if (g != h && g->gpu_wrote && g->wrote_frame > h->used_frame + 2 && g->address < h->address + h->size && h->address < g->address + g->size) return true;
    return false;
}
// Memory is short: give up what hasn't been used for a while. Not what the GPU made, unless it is drawn over, or there is no other way:
// that can't be made again.
static uint32_t n_made_way;
static void say_lost(const Image *h) {
    static int told;
    if (told++ < 60) printf("draw: [%d] LOST: a picture the GPU made is given up: %dx%d, format %#x, at %08x, not used for %u pictures%s\n", (int)gpu_frame - 1000, (int)h->desc.width, (int)h->desc.height,
                            (unsigned)h->desc.format, (unsigned)h->address, (unsigned)(gpu_frame - h->used_frame), h->target ? ", drawn into" : ", copied into");
}
// There may be 50 MiB free, but in small pieces between the pictures: giving up whatever is old frees hundreds of them before one large piece happens to
// come out of it (real Wii U, 28 Dec 2026: 310 pictures, and five that can't be made again). So the store is looked at in the order of its addresses, and
// the one stretch that is cheapest to clear is cleared. What a picture costs: its size, times more the later it was used. all: also, as the dearest, what
// the GPU made. for_: where in the game's memory the new picture lies that needs the room; older ones there are about to be drawn over.
typedef struct { uint32_t at; Image *h; uint32_t cost; } Holder;
enum { PIECES = 4096, NEVER = 0xFFFFFFFF, DEAR = 1u << 22 };
static int by_at(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }
// The pictures of the saves (192x108) and such: the GPU makes them once, long before they are shown, and they take next to nothing. Without them the game
// shows black (seen in Cemu, 28 Dec 2026: three of them given up in the pause menu). ZLAU_SPILL=1: as it was.
static bool keepsake(const Image *h) {
    static int spill = -1;
    if (spill < 0) spill = getenv("ZLAU_SPILL") && atoi(getenv("ZLAU_SPILL"));
    return !spill && h->gpu_wrote && h->bytes <= 256 << 10 && !drawn_over(h);
}
static uint32_t cost_of(const Image *h, bool all, const Texture *for_) {
    uint32_t age = gpu_frame - h->used_frame, kib = (h->bytes >> 10) + 1;
    if (h->loading || !age) return NEVER;
    if (h->gpu_wrote || h->target) {
        if (for_ && h->target && h->address < (uint32_t)for_->address + (uint32_t)for_->storage_size && (uint32_t)for_->address < h->address + h->size) return 1;
        if (age < 2) return NEVER;
        if (drawn_over(h)) return 1;
        return !all || age <= 30 ? NEVER : keepsake(h) ? 32 * DEAR : h->target ? DEAR : 4 * DEAR;      // (copied into: the sheet with the letters, for one. The game never makes that again)
    }
    if (age < 2) return NEVER;
    return kib * (h->ahead ? 1 : h->early ? 64 : age > 120 ? 1 : age > 30 ? 4 : age > 7 ? 16 : 64);
}
static bool clear_stretch(uint32_t size, uint32_t align, bool all, const Texture *for_) {
    static GpuPiece *piece;
    static Holder *holder;
    if (!piece) piece = malloc(PIECES * sizeof *piece);
    if (!holder) holder = malloc(PIECES * sizeof *holder);
    uint32_t from, to, n = piece && holder ? gpu_pieces(piece, PIECES - 1, &from, &to) : 0, nh = 0;
    if (!n) return false;
    qsort(piece, n, sizeof *piece, by_at);
    piece[n].from = piece[n].to = to;                   // (the end)
    for (int b = 0; b < BUCKETS; b++)
        for (Image *h = images[b]; h; h = h->next) {
            if (nh + 2 > PIECES) return false;
            uint32_t cost = cost_of(h, all, for_);
            holder[nh++] = (Holder){ (uint32_t)h->surface.image, h, cost };
            if (h->coarse) holder[nh++] = (Holder){ (uint32_t)h->coarse, h, cost };
        }
    qsort(holder, nh, sizeof *holder, by_at);
    uint32_t need = size + 2 * (align < 256 ? 256 : align) + 256, best = NEVER, best_i = 0, best_k = 0, sum = 0;
    static uint32_t *cost;                              // of each piece: of everybody in it
    if (!cost && !(cost = malloc(PIECES * sizeof *cost))) return false;
    for (uint32_t i = 0, k = 0; i < n; i++) {
        while (k < nh && holder[k].at < piece[i].from) k++;
        cost[i] = k < nh && holder[k].at == piece[i].from ? 0 : NEVER;
        for (; k < nh && holder[k].at == piece[i].from; k++) cost[i] = cost[i] == NEVER || holder[k].cost == NEVER ? NEVER : cost[i] + holder[k].cost;
    }
    for (uint32_t i = 0, k = 0; i <= n; i++) {          // clear pieces i to k-1: free from the end of i-1 to the beginning of k
        uint32_t begin = i ? piece[i - 1].to : from;
        if (k < i) { k = i; sum = 0; }
        while (k < n && piece[k].from - begin < need && cost[k] != NEVER) sum += cost[k++];
        if (piece[k].from - begin >= need) { if (sum < best) { best = sum; best_i = i; best_k = k; } }
        if (k > i) sum -= cost[i];
    }
    if (best == NEVER) return false;
    GX2DrawDone();
    uint32_t gone = 0, bytes = 0;
    for (uint32_t i = best_i; i < best_k; i++)
        for (int b = 0; b < BUCKETS; b++)
            for (Image **p = &images[b]; *p;) {
                if ((uint32_t)(*p)->surface.image != piece[i].from && (uint32_t)(*p)->coarse != piece[i].from) { p = &(*p)->next; continue; }
                if ((*p)->gpu_wrote && all && cost[i] >= DEAR && !drawn_over(*p)) say_lost(*p);
                gone++; bytes += (*p)->bytes;
                destroy(p);
            }
    static int told;
    if (told++ < 100) printf("draw: [%d] room for %u KiB made: %u pictures of %u KiB are out, cost %u\n", (int)gpu_frame - 1000, (unsigned)(size >> 10), (unsigned)gone, (unsigned)(bytes >> 10), (unsigned)best);
    return true;
}
static bool make_room(uint32_t quiet, bool all) {        // all: also what the GPU made, if it has to be
    bool any = false;
    uint32_t gone = 0;
    GX2DrawDone();
    for (int b = 0; b < BUCKETS; b++)
        for (Image **p = &images[b]; *p;) {
            uint32_t age = gpu_frame - (*p)->used_frame;
            bool lost = all && (*p)->gpu_wrote && quiet < 4 && age > 30 && !drawn_over(*p) && !keepsake(*p);
            if (lost) say_lost(*p);
            if (age > quiet && (!(*p)->early || quiet < 4) && (lost || !(*p)->gpu_wrote || drawn_over(*p))) { destroy(p); any = true; gone++; } else p = &(*p)->next;
        }
    static int told;
    if (told++ < 40) printf("draw: [%d] memory was short: %u textures not used for %u pictures are out\n", (int)gpu_frame - 1000, (unsigned)gone, (unsigned)quiet);
    return any;
}
void images_gone(uint32_t from, uint32_t size) {
    bool waited = false;
    for (int b = 0; b < BUCKETS; b++)
        for (Image **p = &images[b]; *p;) {
            if ((*p)->address - from >= size) { p = &(*p)->next; continue; }
            if (!waited) { GX2DrawDone(); waited = true; }
            destroy(p);
        }
}
static void old_sizes_go(void) {                        // of the pictures the GPU draws into: those in whose place something newer has been drawn
    bool waited = false;
    for (int b = 0; b < BUCKETS; b++)
        for (Image **p = &images[b]; *p;) {
            if (!(*p)->target || gpu_frame - (*p)->used_frame < 10 || !drawn_over(*p)) { p = &(*p)->next; continue; }
            if (!waited) { GX2DrawDone(); waited = true; }
            destroy(p);
        }
}
static void images_list(void);
void images_report(void) {
    uint32_t t = 0, tb = 0;
    for (int b = 0; b < BUCKETS; b++) for (Image *h = images[b]; h; h = h->next) if (h->target) { t++; tb += h->bytes; }
    printf("draw: %u textures, %u MiB, of these %u that the GPU draws into, %u MiB; %u filled since the last time\n",
           (unsigned)nimages, (unsigned)(image_bytes >> 20), (unsigned)t, (unsigned)(tb >> 20), (unsigned)uploads);
    gpu_memory_say();
    if (getenv("ZLAU_TEST_ROOM") && (int)gpu_frame - 1000 >= atoi(getenv("ZLAU_TEST_ROOM"))) {      // as if a movie began now (the ending)
        unsetenv("ZLAU_TEST_ROOM");
        images_room(37u << 20);
        gpu_memory_say();
    }
    if (getenv("ZLAU_TEST_SMALL") && gpu_frame > 2150) {        // a test: so many MiB less, in pieces of 1 MiB wherever there is room (and never given back)
        int n = atoi(getenv("ZLAU_TEST_SMALL")), k = 0;
        unsetenv("ZLAU_TEST_SMALL");
        while (k < n && gpu_has_room(1u << 20) && gpu_alloc(1u << 20, 256)) k++;
        printf("draw: %d MiB less for pictures from now on\n", k);
        gpu_memory_say();
    }
    static uint32_t told_way;
    if (n_made_way != told_way) { told_way = n_made_way; printf("draw: %u pictures of an old size made way for new ones, until now\n", (unsigned)n_made_way); }
    if (unpacked) printf("draw: depth unpacked %u times, %u Kpixels, in 100 frames\n", (unsigned)unpacked, (unsigned)(unpacked_pixels >> 10));
    unpacked = unpacked_pixels = 0;
    if (card_n) printf("draw: %u textures from the SD card, %u KiB\n", (unsigned)card_n, (unsigned)(card_bytes >> 10));
    if (getenv("ZLAU_HEAPS")) {                         // what we take ourselves, and the big textures whenever there are more than ever before
        static uint32_t most;
        printf("heap: ours: %u MiB in use, %u MiB of textures\n", (unsigned)((uint32_t)mallinfo().uordblks >> 20) - (unsigned)((gmem_real_end - 0x08000000u) >> 20), (unsigned)(image_bytes >> 20));
        frees_say();
        steps_say();
        if (image_bytes > most + (2u << 20)) { most = image_bytes; images_list(); }
    }
    uploads = card_n = card_bytes = 0;
    old_sizes_go();
}

static void images_list(void) {                         // the big ones, the last used last
    for (uint32_t age = 100000, next; age != ~0u; age = next) {
        next = ~0u;
        for (int b = 0; b < BUCKETS; b++)
            for (Image *h = images[b]; h; h = h->next) {
                uint32_t a = gpu_frame - h->used_frame;
                if (a > 100000) a = 100000;
                if (a < age && (next == ~0u || a > next)) next = a;
                if (a == age && h->bytes >= 256 << 10)
                    fprintf(stderr, "   %5u KiB: %dx%d x%d, %u levels, format %#x at %#x, unused for %u frames%s%s\n", (unsigned)(h->bytes >> 10), (int)h->desc.width,
                            (int)h->desc.height, (int)h->surface.depth, (unsigned)h->desc.levels, (unsigned)h->desc.format, (unsigned)h->address, (unsigned)a,
                            h->target ? ", target" : "", h->fast ? ", fast" : "");
            }
    }
}

Image *image_number(uint32_t n) {
    for (int b = 0; b < BUCKETS; b++) for (Image *h = images[b]; h; h = h->next) if (h->target && h->gpu_wrote && !n--) return h;
    return NULL;
}

static uint32_t pow2(uint32_t n) { uint32_t p = 1; while (p < n) p *= 2; return p; }

static void surface(GX2Surface *s, const TexShape *sh, const TexDesc *d, uint32_t format, GX2SurfaceUse use, GX2TileMode tile) {
    memset(s, 0, sizeof *s);
    s->dim = d->target == TARGET_CUBE ? GX2_SURFACE_DIM_TEXTURE_CUBE : d->target == TARGET_3D ? GX2_SURFACE_DIM_TEXTURE_3D
           : d->target == TARGET_2D_ARRAY || d->target == TARGET_CUBE_ARRAY ? GX2_SURFACE_DIM_TEXTURE_2D_ARRAY : GX2_SURFACE_DIM_TEXTURE_2D;
    s->width = sh->width; s->height = sh->height; s->depth = sh->layers > sh->depth ? sh->layers : sh->depth;
    s->mipLevels = sh->levels; s->format = (GX2SurfaceFormat)format; s->use = use; s->tileMode = tile;
    GX2CalcSurfaceSizeAndAlignment(s);
}

// Where a level of a texture in rows or small tiles lies: bytes from the start of the memory, per row (of pixels or blocks), per layer.
typedef struct { uint32_t offset, row, slice; } Rows;
static bool bc_in_texels(void) {                        // the row length of compressed textures: the console counts pixels, Cemu blocks
    static int known = -1;
    if (known < 0) {
        GX2Surface s = { .dim = GX2_SURFACE_DIM_TEXTURE_2D, .width = 256, .height = 256, .depth = 1, .mipLevels = 1,
                         .format = GX2_SURFACE_FORMAT_UNORM_BC3, .use = GX2_SURFACE_USE_TEXTURE, .tileMode = GX2_TILE_MODE_LINEAR_ALIGNED };
        GX2CalcSurfaceSizeAndAlignment(&s);
        known = s.pitch * 16 * 64 > s.imageSize;
        printf("draw: rows of compressed textures are counted in %s\n", known ? "pixels" : "blocks");
    }
    return known;
}
// All layers of the largest level. Cemu finds layer n of a compressed texture in rows at n times the size of a layer whose rows it counts in pixels,
// not blocks: four times too far (seen with the letters of the area names: layer 4 instead of 1). So there they lie that far apart.
static uint32_t top_size(const GX2Surface *s) {
    uint32_t kind = (uint32_t)s->format & 0x3F;
    bool apart = !gpu_console && s->depth > 1 && s->dim != GX2_SURFACE_DIM_TEXTURE_3D && s->tileMode == GX2_TILE_MODE_LINEAR_ALIGNED && kind >= 0x31 && kind <= 0x35;
    return apart ? s->imageSize * 4 : s->imageSize;
}
static uint32_t mips_at(const GX2Surface *s) { return UP(top_size(s), s->alignment ? s->alignment : 256); }
static Rows rows_of(const Image *h, uint32_t level) {
    const GX2Surface *s = &h->surface;
    LevelShape l = tex_level(&h->shape, level);
    uint32_t bytes = h->fmt->bytes;
    if (h->fmt != h->shape.fmt) { l.wb = l.width; l.hb = l.height; }
    if (h->tiles) {                                     // rows and columns are a multiple of a tile, smaller levels up to a power of two before that
        uint32_t across = tile_row(bytes), pitch = UP(level ? pow2(l.wb) : l.wb, across), rows = UP(level ? pow2(l.hb) : l.hb, 8);
        uint32_t slices = !level ? s->depth : pow2(s->dim == GX2_SURFACE_DIM_TEXTURE_3D ? l.depth : s->depth), size = pitch * rows * bytes;
        Rows r = { level ? mips_at(s) + (level > 1 ? s->mipLevelOffset[level - 1] : 0) : 0, pitch * bytes, size };
        uint32_t end = !level ? s->imageSize : level + 1 < s->mipLevels ? mips_at(s) + s->mipLevelOffset[level] : mips_at(s) + s->mipmapSize;
        static int told;
        if (r.offset + size * slices != end && told++ < 12)
            fprintf(stderr, "draw: level %u of %ux%u x%u in tiles, format %#x: %u bytes expected, GX2 has %u (rows of %u, %u)\n", (unsigned)level, (unsigned)s->width,
                    (unsigned)s->height, (unsigned)s->depth, (unsigned)s->format, (unsigned)(size * slices), (unsigned)(end - r.offset), (unsigned)pitch, (unsigned)s->pitch);
        return r;
    }
    if (level == 0) {
        uint32_t pitch = h->fmt->bw > 1 && bc_in_texels() ? s->pitch / h->fmt->bw : s->pitch;
        return (Rows){ 0, pitch * bytes, top_size(s) / s->depth };
    }
    // smaller levels: sizes go up to a power of two, rows to at least 64 blocks and 256 bytes
    uint32_t pitch = pow2(l.wb), least = 256 / bytes > 64 ? 256 / bytes : 64, rows = pow2(l.hb);
    if (pitch < least) pitch = least;
    Rows r = { mips_at(s) + (level > 1 ? s->mipLevelOffset[level - 1] : 0), pitch * bytes, UP(pitch * bytes * rows, 256) };
    uint32_t end = level + 1 < s->mipLevels ? mips_at(s) + s->mipLevelOffset[level] : mips_at(s) + s->mipmapSize;
    uint32_t slices = pow2(s->dim == GX2_SURFACE_DIM_TEXTURE_3D ? l.depth : s->depth);      // (6 sides of a cube: room for 8)
    if (r.offset + r.slice * slices != end) {           // (the sizes GX2 gives show whether that is right)
        static int told;
        if (told++ < 12)
            fprintf(stderr, "draw: level %u of %ux%u x%u, format %#x: %u bytes expected, GX2 has %u\n", (unsigned)level, (unsigned)s->width, (unsigned)s->height,
                    (unsigned)s->depth, (unsigned)s->format, (unsigned)(r.slice * slices), (unsigned)(end - r.offset));
        r.slice = (end - r.offset) / slices;
    }
    return r;
}

// ZLAU_LOADS=ms: tells of each picture for which more than that went into loading: what, how long, and how long before its first use the game had made the texture
static struct { uint32_t n, bytes, parts, part_bytes, unmade, unready; OSTime read, make, part; int early, late; } loads;
static struct { uint32_t address, ms; bool ready, used; } made[8192];
static int loads_on(void) { static int v = -1; if (v < 0) v = getenv("ZLAU_LOADS") ? atoi(getenv("ZLAU_LOADS")) : 0; return v; }
static uint32_t now_ms(void) { return (uint32_t)OSTicksToMilliseconds(OSGetTime()); }
static bool stand_in(uint32_t address);
// A texture comes from the SD card when it is drawn for the first time, and the game stands still meanwhile: 370 ms for the two big pictures of Link's own effects.
// Those the game keeps from the start, so they are loaded while an area is: one after each picture, as soon as the game has made them.
// Which files: those the list of the map's parts names (ahead_wiiu.h), or ZLAU_EARLY=their numbers, with commas between (0: none)
static uint32_t always[4], nalways;
static struct { uint32_t texture, address; } early[256];
static uint32_t early_in, early_out;                    // written by the game's thread, written by the drawing thread
static bool is_early(uint32_t number) {
    static uint32_t files[16];
    static int n = -1;
    if (!getenv("ZLAU_EARLY")) { for (uint32_t k = 0; k < nalways; k++) if (always[k] == number) return true; return false; }
    if (n < 0) { int k = 0; for (const char *s = getenv("ZLAU_EARLY"); s && *s && k < 16; s = strchr(s, ',') ? strchr(s, ',') + 1 : "") if (atoi(s) > 0) files[k++] = (uint32_t)atoi(s); n = k; }
    for (int k = 0; k < n; k++) if (files[k] == number) return true;
    return false;
}
static void ahead_frame(void);
static void ahead_made(uint32_t texture, uint32_t address);
static void early_frame(void) {
    while (early_out != __atomic_load_n(&early_in, __ATOMIC_ACQUIRE)) {
        uint32_t k = early_out % 256, texture = early[k].texture, address = early[k].address;
        const Texture *t = gptr(texture);
        __atomic_store_n(&early_out, early_out + 1, __ATOMIC_RELEASE);
        if ((uint32_t)t->address != address || !stand_in(address) || !is_early(g_ld32(address + 8)) || !t->d.width) continue;      // (made anew as something else)
        OSTime from = OSGetTime();
        Image *h = image_find(texture, false);
        if (h) h->early = true;
        if (h) printf("draw: [%d] %ux%u loaded early, at %08x, %u us\n", (int)gpu_frame - 1000, (unsigned)t->d.width, (unsigned)t->d.height, (unsigned)address, (unsigned)OSTicksToMicroseconds(OSGetTime() - from));
        return;
    }
}
void texture_made(uint32_t texture, uint32_t address) { // (on a thread of the game)
    if (address) ahead_made(texture, address);
    if (address && stand_in(address) && is_early(g_ld32(address + 8))) {
        uint32_t k = early_in;
        if (k - __atomic_load_n(&early_out, __ATOMIC_ACQUIRE) < 256) { early[k % 256].texture = texture; early[k % 256].address = address; __atomic_store_n(&early_in, k + 1, __ATOMIC_RELEASE); }
    }
    if (!loads_on() || !address) return;
    uint32_t k = (address >> 9) * 2654435761u >> 19;
    made[k].address = address; made[k].ms = now_ms(); made[k].ready = stand_in(address); made[k].used = false;
}
void loads_part(uint32_t bytes, OSTime from) { loads.parts++; loads.part_bytes += bytes; loads.part += OSGetTime() - from; }
void loads_frame(void) {                                // (at the end of each picture, on the drawing thread)
    early_frame();
    ahead_frame();
    if (!loads_on()) return;
    uint32_t read = (uint32_t)OSTicksToMicroseconds(loads.read), make = (uint32_t)OSTicksToMicroseconds(loads.make), part = (uint32_t)OSTicksToMicroseconds(loads.part);
    if (read + make + part > (uint32_t)loads_on() * 1000)
        printf("loads: [%d] %u textures, %u KiB: read %u us, made ready %u us; the game had made them %d to %d ms before (%u not known, %u without their data then); %u shaders, %u KiB, %u us\n",
               (int)gpu_frame - 1000, (unsigned)loads.n, (unsigned)(loads.bytes >> 10), (unsigned)read, (unsigned)make, loads.early, loads.late, (unsigned)loads.unmade, (unsigned)loads.unready,
               (unsigned)loads.parts, (unsigned)(loads.part_bytes >> 10), (unsigned)part);
    memset(&loads, 0, sizeof loads);
    if (gpu_frame % 100) return;
    uint32_t n[2] = { 0, 0 }, kib[2] = { 0, 0 }, big[2] = { 0, 0 };                 // made and still there: used, never used
    for (int k = 0; k < 8192; k++) {
        if (!made[k].address || !stand_in(made[k].address)) continue;
        uint32_t size = g_ld32(made[k].address + 16) >> 10;
        n[!made[k].used]++; kib[!made[k].used] += size; if (size >= 256) big[!made[k].used] += size;
    }
    printf("loads: [%d] of the textures on the card that the game has made: %u used, %u KiB (%u in big ones); %u not yet, %u KiB (%u in big ones)\n", (int)gpu_frame - 1000,
           (unsigned)n[0], (unsigned)kib[0], (unsigned)big[0], (unsigned)n[1], (unsigned)kib[1], (unsigned)big[1]);
}
static void loads_texture(const Image *h, uint32_t bytes, OSTime from, OSTime between) {
    uint32_t address = h->address;
    if (bytes >= 32768 && gpu_frame > 2700)
        for (const Image *o = images[BUCKET(address)]; o; o = o->next)
            if (o != h && o->address == address) printf("loads: at %08x there is another one: %ux%u, %u levels, format %#x, flags %#x, stride %u, blocks %u; now levels %u, flags %#x, stride %u, blocks %u\n", (unsigned)address, (unsigned)o->desc.width, (unsigned)o->desc.height,
                (unsigned)o->desc.levels, (unsigned)o->desc.format, (unsigned)o->desc.flags, (unsigned)o->desc.stride, (unsigned)o->desc.block_height_log2, (unsigned)h->desc.levels, (unsigned)h->desc.flags, (unsigned)h->desc.stride, (unsigned)h->desc.block_height_log2);
    if (bytes >= 32768 && gpu_frame > 2700) printf("loads: [%d] file %u at %u, %u KiB: %ux%u x%u, format %#x, %u levels; read %u us, made ready %u us\n", (int)gpu_frame - 1000, (unsigned)g_ld32(address + 8),
        (unsigned)g_ld32(address + 12), (unsigned)(bytes >> 10), (unsigned)h->desc.width, (unsigned)h->desc.height, (unsigned)h->desc.depth, (unsigned)h->desc.format, (unsigned)h->shape.levels,
        (unsigned)OSTicksToMicroseconds(between - from), (unsigned)OSTicksToMicroseconds(OSGetTime() - between));
    uint32_t k = (address >> 9) * 2654435761u >> 19;
    if (made[k].address != address) loads.unmade++;
    else {
        int before = (int)(now_ms() - made[k].ms);
        if (loads.n == loads.unmade || before < loads.early) loads.early = before;
        if (before > loads.late) loads.late = before;
        loads.unready += !made[k].ready;
        made[k].used = true;
    }
    loads.n++; loads.bytes += bytes; loads.read += between - from; loads.make += OSGetTime() - between;
}

// The pixels of the game's own textures stay on the SD card (tools/m6/textures.py --pixels). In the game's memory there are 512 bytes instead:
// "ZLAUPIX1", the number of the file with the pixels, where in it, how many bytes, a checksum.
static bool stand_in(uint32_t address) { return address + 512 <= gmem_real_end && !memcmp(gptr(address), "ZLAUPIX1", 8); }

// Room for a moment, zeros if asked for: from the C library, else from the pictures' store. gpu_free() takes both back
static void *for_now(uint32_t size, uint32_t align, bool zeros) {
    void *p = memalign(align, UP(size, align));
    if (!p) p = gpu_alloc(size, align);
    if (p && zeros) memset(p, 0, size);
    return p;
}
static OsMutex card_lock = OS_MUTEX_INIT;               // (the drawing thread and the helper of ahead_wiiu.h)
static uint8_t *from_card_(uint32_t address, uint32_t want) {       // (free it after use)
    static struct { int fd; uint32_t number, used; } open_files[8];
    static uint32_t clock;
    uint32_t number = g_ld32(address + 8), at = g_ld32(address + 12), size = g_ld32(address + 16);
    int k = -1;
    for (int i = 0; i < 8; i++) if (open_files[i].used && open_files[i].number == number) k = i;
    if (k < 0) {
        k = 0;
        for (int i = 1; i < 8; i++) if (open_files[i].used < open_files[k].used) k = i;
        if (open_files[k].used) close(open_files[k].fd);
        open_files[k].used = 0;
        char path[128];
        snprintf(path, sizeof path, "%s/%04u.pix", getenv("ZLAU_PIXELS") ? getenv("ZLAU_PIXELS") : "fs:/vol/external01/zlau/pixels", (unsigned)number);
        open_files[k].fd = open(path, O_RDONLY);
        if (open_files[k].fd < 0) { gpu_warn("a file with pixels is missing, number", number); return NULL; }
        open_files[k].number = number;
    }
    open_files[k].used = ++clock;
    uint8_t *p = for_now(UP(want, 64), 64, false);                      // (the console reads straight into memory that starts on such a border)
    if (!p) { gpu_warn("no memory to read a texture, KiB", want >> 10); return NULL; }
    if (size < want) memset(p + size, 0, want - size); else size = want;
    for (uint32_t done = 0; done < size;) {
        long r = file_read_at(open_files[k].fd, p + done, size - done, at + done);
        if (r <= 0) { gpu_warn("the pixels of a texture can't be read, file", number); gpu_free(p); return NULL; }
        done += (uint32_t)r;
    }
    card_n++; card_bytes += size;
    return p;
}
static uint8_t *from_card(uint32_t address, uint32_t want) {
    os_lock(&card_lock);
    uint8_t *p = from_card_(address, want);
    os_unlock(&card_lock);
    return p;
}

static uint64_t hash_of(const Image *h) {
    const uint32_t *p = gptr(h->address);
    uint64_t a = 0x9E3779B97F4A7C15ull;
    for (uint32_t n = stand_in(h->address) ? 4 : h->size / 8; n--; p += 2) a = (a ^ ((uint64_t)p[0] << 32 | p[1])) * 0x100000001B3ull + (a >> 47);
    return a;
}

static bool pixels(Image *h, OSTime *between) {         // from the game's memory or the card; false: there are none
    uint8_t *to = h->surface.image, *card = stand_in(h->address) ? from_card(h->address, h->size) : NULL, *from = card ? card : gptr(h->address);
    uint32_t layer = (uint32_t)tex_layer_size(&h->shape);
    bool whole = true;
    if (!card && stand_in(h->address)) return false;
    *between = OSGetTime();
    for (uint32_t m = 0; m < h->shape.levels; m++) {
        LevelShape l = tex_level(&h->shape, m);
        Rows r = rows_of(h, m);
        uint32_t region[6] = { 0, 0, 0, l.wb, l.hb, l.depth }, bytes = h->fmt->bytes, wide = l.wb, high = l.hb;
        bool decode = h->fmt != h->shape.fmt, straight = h->desc.flags & TEXTURE_FLAG_LINEAR;
        if (decode) { wide = l.width; high = l.height; }
        uint32_t row = r.row, slice = r.slice;
        uint8_t *rows = NULL, *blocks = NULL;           // in rows first, whole tiles
        if (h->tiles) {
            row = UP(wide, 8) * bytes;
            slice = row * UP(high, 8);
            if (!(rows = for_now(l.depth * slice, 64, true))) { gpu_warn("no memory to order a texture, KiB", l.depth * slice >> 10); whole = false; break; }
        }
        if (decode && !(blocks = for_now(l.wb * l.hb * 16, 64, false))) { gpu_warn("no memory to decode a texture, KiB", l.wb * l.hb >> 6); gpu_free(rows); whole = false; break; }
        for (uint32_t k = 0; k < h->shape.layers; k++) {
            uint8_t *out = rows ? rows : to + r.offset + k * r.slice;
            if (straight) for (uint32_t y = 0; y < l.hb; y++) memcpy(out + y * row, from + y * h->desc.stride, l.wb * h->shape.fmt->bytes);
            else if (decode) {
                tex_copy_level(from + k * layer + l.offset, blocks, &h->shape, &l, region, l.wb * 16, l.wb * l.hb * 16, 1);
                astc_decode(blocks, l.wb * 16, l.width, l.height, h->shape.fmt->bw, h->shape.fmt->bh, h->desc.format >= 0x87, out, row);
            } else tex_copy_level(from + k * layer + l.offset, out, &h->shape, &l, region, row, slice, 1);
            if (rows) for (uint32_t z = 0; z < l.depth; z++) tile_all(to + r.offset + (k + z) * r.slice, r.row, rows + z * slice, row, UP(wide, 8), UP(high, 8), bytes);
        }
        gpu_free(rows);
        gpu_free(blocks);
    }
    gpu_free(card);
    return whole;
}
static void fill(Image *h) {
    OSTime began = OSGetTime(), between = began;
    bool card = stand_in(h->address);
    if (!pixels(h, &between)) {                         // (the next pictures try again: it stayed empty for good, and texts were black or white boxes)
        if (h->failed++ < 30) h->filled = false;
        return;
    }
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, h->surface.image, h->bytes);
    if (loads_on()) loads_texture(h, card ? h->size : 0, began, between);
    uploads++;
}

// There are 32 MiB of fast memory, and the pictures the game draws into need more. First come, first served left the picture of the whole scene in the slow memory,
// while a copy that is hardly ever read had 7 MiB of the fast. So, some frames after such a picture was made, and now and then later:
// first what gets many draws in each frame, then the rest that is drawn into, small ones first; what is only copied into stays outside.
// ZLAU_PLACE=0: first come, first served. 2: moves more than it has to, to see whether pictures survive it.
// In Cemu only if ZLAU_PLACE=1 says so: there the processor doesn't see what the GPU drew, so what is kept over several frames would be lost.
static uint32_t old_sizes_at;                           // the frame to throw away the targets of the resolution before (old_sizes_go)
static uint32_t place_at;                               // the frame to look at it again
static bool place_anew;                                 // a new one: count from the start
static int place_class(const Image *h, uint32_t frames) {
    static int big = -1;                                // the shadow map (16 MiB) before everything else: unpacking it takes a third of the time there. ZLAU_PLACE_BIG=0: not
    if (big < 0) big = getenv("ZLAU_PLACE_BIG") ? atoi(getenv("ZLAU_PLACE_BIG")) : 1;
    if (big == 1 && h->bytes > 8u << 20 && gpu_frame - h->used_frame <= 3 && h->draws) return 4;
    if (gpu_frame - h->used_frame > 3 || h->bytes > 8u << 20 || !h->draws) return 0;
    // The finished picture is the only large one that is used in every frame. Its one step over the whole screen calculates longer than it writes: 0.90 ms in slow memory,
    // too, while the glow's last step takes 0.43 ms in the fast and 1.12 in the slow (real Wii U). So the glow's comes first. But without this
    // each picture is 0.3 to 1 ms faster in all three areas (measured later), so the standard is ZLAU_PLACE_LAST=0: not;
    // 1: of two as large as each other the one drawn into more often comes first, 2: less often
    static int last = -1;
    if (last < 0) last = getenv("ZLAU_PLACE_LAST") ? atoi(getenv("ZLAU_PLACE_LAST")) : 0;
    if (last && h->every && !h->twin && !h->depth && h->bytes > 1u << 20) return 1;
    return h->draws >= 10 * frames ? 3 : 2;             // (the game draws every other frame into another one)
}
static void place_set(Image *h, void *p, bool is_fast) {
    h->surface.image = p;
    h->surface.mipmaps = h->surface.mipmapSize ? (uint8_t *)p + mips_at(&h->surface) : NULL;
    for (ImageView *v = h->views, *n; v; v = n) { n = v->next; free(v); }
    h->views = NULL;
    h->fast = is_fast;
}
// The game has two of nearly everything it draws into, for every other frame. In a frame it only looks at the ones of that frame, so two such pictures can lie at
// the same place: half the room. That is seen, not known: so whoever draws into one says so first (image_take), and whoever reads one asks whether it is still there
// (image_check). If one was read after the other had its place, the log says so and nothing is shared any more.
// ZLAU_TWINS=0: off
static bool twins_off;
static uint32_t twins, twins_taken;
static bool twins_on(void) { static int on = -1; if (on < 0) on = getenv("ZLAU_TWINS") ? atoi(getenv("ZLAU_TWINS")) : gpu_console; return on && !twins_off; }
static void untwin(Image *h, bool keep) {               // h gets a place of its own; keep: with what is there now
    void *p = gpu_alloc(h->bytes, h->surface.alignment);
    if (!p) { gpu_warn("no memory to part two pictures, KiB", h->bytes >> 10); return; }
    image_flush();
    GX2DrawDone();
    DCInvalidateRange(h->surface.image, h->bytes);
    if (keep) memcpy(p, h->surface.image, h->bytes); else memset(p, 0, h->bytes);
    DCFlushRange(p, h->bytes);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, p, h->bytes);
    h->twin->twin = NULL; h->twin->holds = true;
    h->twin = NULL; h->holds = true;
    place_set(h, p, false);
    draw_reset();
}
void image_part(Image *h) { if (h->twin) untwin(h, h->holds); }
bool image_take(Image *h) {
    Image *o = h->twin;
    if (!o || h->holds) return false;
    if (o->used_frame == gpu_frame) {                   // both in one frame: not what was expected, but nothing is lost yet
        printf("draw: picture %u: two pictures of %ux%u that shared a place are used at once: parted\n", (unsigned)gpu_frame - 1000, (unsigned)h->desc.width, (unsigned)h->desc.height);
        twins_off = true;
        untwin(o, true);
        return true;
    }
    copy_rewrites(o, true);                             // (copies from the other that were put off)
    image_flush();
    h->holds = true; o->holds = false;
    h->coarse_on = h->packed = o->packed = false;       // (its small table is about what was there before; a clear puts it to use again)
    twins_taken++;
    draw_reset();
    return true;
}
bool image_check(Image *h) {
    if (!h->twin || h->holds) return false;
    printf("draw: picture %u: a picture of %ux%u, format %#x, is read after another took its place: WRONG in this picture; nothing is shared any more\n", (unsigned)gpu_frame - 1000,
           (unsigned)h->desc.width, (unsigned)h->desc.height, (unsigned)h->desc.format);
    twins_off = true;
    untwin(h, true);
    return true;
}
static void images_twin(Image **all, int n) {
    for (int i = 0; i < n; i++) {
        Image *a = all[i];
        if (a->twin || a->copied || a->every || !a->draws || a->bytes > 8u << 20 || a->bytes < 100u << 10 || a->shape.levels != 1 || a->surface.depth != 1 || gpu_frame - a->used_frame > 3) continue;
        for (int k = i + 1; k < n; k++) {
            Image *b = all[k];
            if (b->twin || b->copied || b->every || !b->draws || !same(&a->desc, &b->desc) || gpu_frame - b->used_frame > 3 || !((a->used_frame ^ b->used_frame) & 1)) continue;
            if (a->fast < b->fast || (a->fast == b->fast && a->used_frame < b->used_frame)) { Image *h = a; a = b; b = h; }     // (a's place stays)
            Image *last = a->used_frame > b->used_frame ? a : b;
            if (last != a) { DCInvalidateRange(b->surface.image, b->bytes); memcpy(a->surface.image, b->surface.image, b->bytes); DCFlushRange(a->surface.image, a->bytes);
                             GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, a->surface.image, a->bytes); }
            gpu_free(b->surface.image);
            place_set(b, a->surface.image, a->fast);
            a->twin = b; b->twin = a;
            a->holds = last == a; b->holds = last == b;
            twins++;
            break;
        }
    }
}
static bool place_move(Image *h, bool to_fast) {
    uint32_t align = h->surface.alignment > 256 ? h->surface.alignment : 256;
    void *p = to_fast ? gpu_alloc_fast(h->bytes, align) : gpu_alloc(h->bytes, align);
    if (!p) return false;
    DCInvalidateRange(h->surface.image, h->bytes);      // (the GPU wrote it, and is finished)
    memcpy(p, h->surface.image, h->bytes);              // the same order of tiles at both places
    DCFlushRange(p, h->bytes);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, p, h->bytes);
    gpu_free(h->surface.image);
    place_set(h, p, to_fast);
    if (h->twin) place_set(h->twin, p, to_fast);
    return true;
}
void images_place(void) {
    if (old_sizes_at && gpu_frame >= old_sizes_at) {
        old_sizes_at = 0;
        if (!getenv("ZLAU_SPILL")) old_sizes_go();
    }
    static int on = -1;
    static uint32_t looked;
    static bool full;                                   // even from scratch not everything fits: no need to try again until something new comes
    if (on < 0) on = getenv("ZLAU_PLACE") ? atoi(getenv("ZLAU_PLACE")) : gpu_console;
    if (!on || !place_at || gpu_frame < place_at) return;
    uint32_t frames = gpu_frame - looked;
    bool first = place_anew || frames > 1000;           // (then only start to count)
    if (place_anew) full = false;
    place_anew = false;
    looked = gpu_frame;
    place_at = gpu_frame + (first ? 10 : 300);
    Image *all[128];
    int n = 0, moved = 0;
    for (int b = 0; b < BUCKETS; b++)
        for (Image *h = images[b]; h; h = h->next) if (h->target && n < 128) all[n++] = h;
    if (!first && twins_on()) {
        uint32_t before = twins;
        image_flush();
        for (int i = 0; i < n; i++) if (all[i]->packed && (!all[i]->twin || all[i]->holds)) image_unpack(all[i]);
        image_flush();
        GX2DrawDone();
        images_twin(all, n);
        if (twins != before) { draw_reset(); full = false; printf("draw: picture %u: %u more pairs of pictures share a place, %u in all\n", (unsigned)gpu_frame - 1000, (unsigned)(twins - before), (unsigned)twins); }
    }
    for (int i = 0; i < n; i++)                         // of two that share a place, only one is asked
        if (all[i]->twin && all[i] < all[i]->twin) { all[i]->draws += all[i]->twin->draws; all[i]->twin->draws = 0; }
    for (int i = 0; i < n;) if (all[i]->twin && all[i] > all[i]->twin) all[i] = all[--n]; else i++;
    if (!first) {
        for (int i = 1; i < n; i++)                     // the best first
            for (int k = i; k; k--) {
                int x = place_class(all[k], frames), y = place_class(all[k - 1], frames);
                if (x < y || (x == y && (all[k]->bytes > all[k - 1]->bytes || (all[k]->bytes == all[k - 1]->bytes && (getenv("ZLAU_PLACE_LAST") && atoi(getenv("ZLAU_PLACE_LAST")) == 2 ? all[k]->draws >= all[k - 1]->draws : all[k]->draws <= all[k - 1]->draws))))) break;
                Image *h = all[k]; all[k] = all[k - 1]; all[k - 1] = h;
            }
        uint32_t room = fast_size() > 1u << 20 ? fast_size() - (1u << 20) : 0;      // (1 MiB for the tables of coarse depth)
        bool want[128];
        for (int i = 0; i < n; i++) {
            want[i] = place_class(all[i], frames) && all[i]->bytes <= room;
            if (want[i]) room -= all[i]->bytes;
            moved += on == 2 ? want[i] != all[i]->fast : want[i] && !all[i]->fast;      // (as long as nothing wants to get in, everything stays where it is)
        }
        if (moved && !full) {
            for (int i = 0; i < n; i++) {
                Image *h = all[i]->twin && !all[i]->holds ? all[i]->twin : all[i];
                if ((want[i] || all[i]->fast) && h->packed) image_unpack(h);
            }
            image_flush();
            GX2DrawDone();
            moved = 0;
            for (int i = 0; i < n; i++) if (!want[i] && all[i]->fast) moved += place_move(all[i], false);
            int no_room = 0;
            for (int i = 0; i < n; i++) if (want[i] && !all[i]->fast) { if (place_move(all[i], true)) moved++; else no_room++; }
            if (no_room) {                              // enough is free, but in pieces: everything out, and in again, the best first
                for (int i = 0; i < n; i++) if (all[i]->fast) moved += place_move(all[i], false);
                no_room = 0;
                for (int i = 0; i < n; i++) if (want[i]) { if (place_move(all[i], true)) moved++; else no_room++; }
                printf("draw: the fast memory was filled anew; %d targets don't fit\n", no_room);
                full = no_room > 0;
            }
            draw_reset();
            printf("draw: picture %u: %d targets moved; in the fast memory now:", (unsigned)gpu_frame - 1000, moved);
            for (int i = 0; i < n; i++) if (all[i]->fast) printf(" %ux%u %x (%u draws)", (unsigned)all[i]->desc.width, (unsigned)all[i]->desc.height, (unsigned)all[i]->address, (unsigned)(all[i]->draws / frames));
            printf("\n");
        }
    }
    for (int i = 0; i < n; i++) all[i]->draws = 0;
    for (int b = 0; b < BUCKETS; b++) for (Image *h = images[b]; h; h = h->next) { h->draws = 0; h->every = false; }
}

static bool no_making_room;                             // (for a texture nobody needs yet nothing else has to go)
// The game has changed its resolution, and there isn't room for all its pictures in both sizes: the one of the old size, in whose place the new one
// is about to be drawn, goes at once. (Without that, on the console, on the way from 1280x720 to 1152x648, textures in use were thrown out instead.)
static bool make_way(uint32_t address, const TexDesc *d) {
    bool any = false;
    for (Image **p = &images[BUCKET(address)]; *p;) {
        const Image *o = *p;
        if (o->address != address || !o->target || o->used_frame == gpu_frame || (o->desc.width == d->width && o->desc.height == d->height)) { p = &(*p)->next; continue; }
        if (!any) GX2DrawDone();
        any = true; n_made_way++;
        destroy(p);
    }
    return any;
}
// Cemu only. It knows pictures by their address, and when the colors of the scene and their depth trade places in memory, at the same size, nothing is drawn for one
// picture and the old depth shows: all red, or black (28 Dec 2026: in both runs with such a trade, and in none without). So a picture never goes where one of the other
// kind and of the same size was last. The console's chip knows only memory. ZLAU_DODGE=0: not.
static struct { uint32_t at, size; bool depth; } was_at[1024];
static bool trades(const Image *h, const void *at, bool now) {
    uint32_t k = ((uint32_t)at >> 11 ^ (uint32_t)at >> 21) % 1024, size = h->desc.width << 16 | h->desc.height;
    for (int i = 0; was_at[k].at && was_at[k].at != (uint32_t)at && i < 1024; i++) k = (k + 1) % 1024;
    bool other = was_at[k].at == (uint32_t)at && was_at[k].size == size && was_at[k].depth != h->depth;
    if (now) { was_at[k].at = (uint32_t)at; was_at[k].size = size; was_at[k].depth = h->depth; }
    return other;
}
static void dodge(Image *h, uint32_t align) {
    static int on = -1;
    static uint32_t n, left;
    if (on < 0) on = !(getenv("ZLAU_DODGE") && !atoi(getenv("ZLAU_DODGE")));
    if (on && trades(h, h->surface.image, false)) {
        void *no[8], *p = NULL;
        int k = 0;
        for (; k < 8 && (p = gpu_alloc_picture(h->bytes, align, false)) && trades(h, p, false); k++) no[k] = p;
        if (k == 8) p = NULL;
        while (k) gpu_free(no[--k]);
        if (p) { gpu_free(h->surface.image); h->surface.image = p; h->fast = false; n++; } else left++;
        printf("draw: [%d] %ux%u, format %x, at %08x would trade places in Cemu's list: %u put elsewhere, %u not\n", (int)gpu_frame - 1000, (unsigned)h->desc.width, (unsigned)h->desc.height,
               (unsigned)h->desc.format, (unsigned)h->address, (unsigned)n, (unsigned)left);
    }
    trades(h, h->surface.image, true);
}
static Image *create(const Texture *t, bool target) {
    if (target) { place_at = gpu_frame + 2; place_anew = true; old_sizes_at = gpu_frame + 12; }
    bool waited = false;                                // others in the same place, of another size: the game's resolution has changed
    if (target)
        for (Image **p = &images[BUCKET((uint32_t)t->address)]; *p;) {
            if ((*p)->address != (uint32_t)t->address || !(*p)->target || gpu_frame - (*p)->used_frame < 3) { p = &(*p)->next; continue; }
            if (!waited) { GX2DrawDone(); waited = true; }
            destroy(p);
        }
    Image *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    h->desc = t->d;
    h->address = (uint32_t)t->address;
    h->size = (uint32_t)t->storage_size;
    tex_shape(&t->d, &h->shape);
    h->fmt = is_astc(t->d.format) ? nvn_format(0x25) : h->shape.fmt;
    uint32_t kind = h->shape.fmt->kind;
    h->depth = kind == FORMAT_DEPTH || kind == FORMAT_DEPTH_STENCIL;
    h->target = target;
    GX2SurfaceUse use = !target || h->fmt->bw > 1 ? GX2_SURFACE_USE_TEXTURE
                      : (GX2SurfaceUse)(GX2_SURFACE_USE_TEXTURE | (h->depth ? GX2_SURFACE_USE_DEPTH_BUFFER : GX2_SURFACE_USE_COLOR_BUFFER));
    // What the CPU makes: compressed always in tiles (the console's chip knows no other way), the rest too, unless the game has it in rows or in depth
    h->tiles = !target && (h->fmt->bw > 1 || (!(t->d.flags & TEXTURE_FLAG_LINEAR) && t->d.target != TARGET_3D)) && !getenv("ZLAU_ROWS");
    surface(&h->surface, &h->shape, &t->d, format_of(t->d.format).gx2, use,
            target ? GX2_TILE_MODE_DEFAULT : h->tiles ? GX2_TILE_MODE_TILED_1D_THIN1 : GX2_TILE_MODE_LINEAR_ALIGNED);
    GX2Surface *s = &h->surface;
    uint32_t align = s->alignment > 256 ? s->alignment : 256;
    h->bytes = s->mipmapSize ? mips_at(s) + s->mipmapSize : top_size(s);
    if (target) s->image = gpu_alloc_fast(h->bytes, align);
    h->fast = s->image != NULL;
    if (!s->image) s->image = gpu_alloc_picture(h->bytes, align, false);
    if (!s->image && target && make_way(h->address, &t->d)) s->image = gpu_alloc_picture(h->bytes, align, false);
    if (!s->image && !no_making_room && movie_lends()) s->image = gpu_alloc_picture(h->bytes, align, false);
    if (!s->image && no_making_room) { free(h); return NULL; }
    for (int all = 0; all < 2; all++) {                 // (first without what can't be made again)
        for (int i = 0; i < 3 && !s->image && clear_stretch(h->bytes + i * 0x8000, align, all, target ? t : NULL); i++) s->image = gpu_alloc_picture(h->bytes, align, false);
        if (!s->image) s->image = gpu_alloc_picture(h->bytes, align, true);
    }
    while (!s->image && ahead_drop(0)) s->image = gpu_alloc_picture(h->bytes, align, true);
    for (uint32_t quiet = 120; !s->image; quiet /= 4) { // no such stretch: everything old goes, wherever it is
        bool any = make_room(quiet, true);
        s->image = gpu_alloc_picture(h->bytes, align, true);
        if (!any && quiet < 4) break;
    }
    if (!s->image) {
        static int told;
        if (!told) images_list();
        if (told < 20) gpu_memory_say();
        if (told++ < 20) fprintf(stderr, "draw: no memory for a texture of %u KiB (%u in use, %u MiB)\n", (unsigned)(h->bytes >> 10), (unsigned)nimages, (unsigned)(image_bytes >> 20));
        free(h);
        return NULL;
    }
    if (target && !gpu_console) dodge(h, align);
    s->mipmaps = s->mipmapSize ? (uint8_t *)s->image + mips_at(s) : NULL;
    memset(s->image, 0, h->bytes);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, s->image, h->bytes);
    if (target) dark_note("new, empty: %ux%u, format %x, at %08x, memory %08x to %08x", (unsigned)h->desc.width, (unsigned)h->desc.height, (unsigned)h->desc.format, (unsigned)h->address, (unsigned)h->surface.image, (unsigned)h->surface.image + (unsigned)h->bytes);
    image_bytes += h->bytes;
    nimages++;
    h->next = images[BUCKET(h->address)];
    images[BUCKET(h->address)] = h;
    return h;
}

#include "ahead_wiiu.h"

void images_room(uint32_t size) {
    while (!gpu_has_room(size) && ahead_drop(0)) { }
    for (int all = 0; all < 2 && !gpu_has_room(size); all++) {
        clear_stretch(size, 0x1000, all, NULL);
        for (uint32_t quiet = 120; !gpu_has_room(size); quiet /= 4) if (!make_room(quiet, all) && quiet < 4) break;
    }
    printf("draw: room for %u KiB: %s\n", (unsigned)(size >> 10), gpu_has_room(size) ? "made" : "NOT TO BE HAD");
}

// The sheets of letters: the game says when it has written into one (letters.c), from any thread. All other changes of what the processor draws are looked for.
static struct { volatile uint32_t at, n; } sheet[4];
void gpu_letters_written(uint32_t at) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);            // (the pixels first)
    for (int i = 0; i < 4; i++) {
        uint32_t none = 0;
        if (sheet[i].at != at && !(sheet[i].at == 0 && (__atomic_compare_exchange_n(&sheet[i].at, &none, at, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) || none == at))) continue;
        os_add(&sheet[i].n, 1);
        return;
    }
}
static uint32_t letters_of(uint32_t at) { for (int i = 0; i < 4 && sheet[i].at; i++) if (sheet[i].at == at) return sheet[i].n; return 0; }

Image *image_find(uint32_t texture, bool as_target) {
    if (!texture) return NULL;
    const Texture *t = gptr(texture);
    if (!t->address || !t->d.width) return NULL;
    Image *h = NULL;
    for (Image **p = &images[BUCKET((uint32_t)t->address)]; *p; p = &(*p)->next)
        if ((*p)->address == (uint32_t)t->address && same(&(*p)->desc, &t->d)) {
            if (as_target && !(*p)->target) {           // the GPU is about to draw into one we took for the CPU's
                GX2DrawDone();
                gpu_warn("texture became a target, format", t->d.format);
                destroy(p);
            } else h = *p;
            break;
        }
    // (the game's memory for the GPU alone has addresses, but nothing behind them: see arena.c)
    bool gpus = t->d.flags & TEXTURE_FLAG_COMPRESSIBLE || (t->address + t->storage_size > gmem_real_end && !stand_in((uint32_t)t->address));
    if (!h && !(h = create(t, as_target || gpus))) return NULL;
    if (h->loading) ahead_wait(h);
    if (h->ahead) { ahead_check(h); ahead_leaves(h); ahead.hits++; ahead.hit_bytes += h->bytes; }
    if (h->used_frame + 1 == gpu_frame) h->every = true;
    h->used_frame = gpu_frame;
    if (h->target || h->gpu_wrote) return h;
    // the CPU's: is it still the same? One that changed lately is looked at in every frame, others now and then
    uint32_t letters = letters_of(h->address);          // (read before the pixels: what is written from now on counts for the next time)
    bool told = letters != h->letters;
    static int check = -1;
    static uint32_t looked_in;
    if (check < 0) check = getenv("ZLAU_TRACE_CHANGES") ? atoi(getenv("ZLAU_TRACE_CHANGES")) : 0;
    if (check > 1 && letters && h->filled && !told && looked_in != gpu_frame) {   // a test: does it ever change without a word?
        looked_in = gpu_frame;
        static uint32_t looks, wrong;
        bool other = hash_of(h) != h->hash && letters_of(h->address) == letters;
        wrong += other;
        if (++looks % 100 == 0 || other) printf("letters: [%d] looked %u times, %u of them changed without a word\n", (int)gpu_frame - 1000, (unsigned)looks, (unsigned)wrong);
    }
    if (h->filled && !told && (h->checked == gpu_frame || (gpu_frame - h->changed > 60 && gpu_frame - h->checked < 30))) return h;
    if (!h->filled && h->failed && h->checked == gpu_frame) return h;      // (once per picture is enough)
    uint32_t looked = h->checked;
    h->checked = gpu_frame;
    gpu_time(T_TEXTURES);
    uint64_t now = hash_of(h);
    gpu_time(T_HASH);
    if (h->filled && now == h->hash) { h->letters = letters; return h; }
    if (h->filled && getenv("ZLAU_TRACE_CHANGES")) printf("change: [%d] %dx%d, format %#x, flags %#x, at %08x, %u KiB, last looked at %u pictures ago\n", (int)gpu_frame - 1000, (int)h->desc.width, (int)h->desc.height, (unsigned)h->desc.format,
                                                            (unsigned)h->desc.flags, (unsigned)h->address, (unsigned)(h->size >> 10), (unsigned)(gpu_frame - looked));
    h->letters = letters;
    if (h->filled) { h->changed = letters ? gpu_frame - 1000 : gpu_frame; GX2DrawDone(); } else h->changed = gpu_frame - 1000;
    h->hash = now;
    h->filled = true;
    fill(h);
    gpu_time(T_FILL);
    return h;
}
void images_touched(uint32_t texture) {
    const Texture *t = gptr(texture);
    for (Image *h = images[BUCKET((uint32_t)t->address)]; h; h = h->next)
        if (h->address == (uint32_t)t->address) { h->checked = gpu_frame - 1; h->changed = gpu_frame; if (!h->target) h->gpu_wrote = false; }
}

static bool dirty_color, dirty_depth;
static uint32_t writes = 1, writes_out = 1;            // how often anything was drawn into; how often when the chip last put all of it into memory
bool image_new(const Image *h) { return h->wrote_at > writes_out; }
void image_written(Image *h) { h->gpu_wrote = true; h->wrote_at = ++writes; h->wrote_frame = gpu_frame; if (h->depth) dirty_depth = true; else dirty_color = true; if (h->coarse_on) h->packed = true; }
void image_flush(void) {
    if (dirty_color) GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE), NULL, 0xFFFFFFFF);
    if (dirty_depth) GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE), NULL, 0xFFFFFFFF);
    dirty_color = dirty_depth = false;
    writes_out = writes;
}

void image_level(const Image *h, const TextureView *v, uint32_t *level, uint32_t *layer) {
    *level = v->set & VIEW_LEVELS ? v->base_level : 0;
    *layer = v->set & VIEW_LAYERS ? v->min_layer : 0;
    if (*level >= h->shape.levels) *level = 0;
    if (*layer >= h->surface.depth) *layer = 0;
}

const GX2Texture *image_texture(Image *h, const TexDesc *d, const TextureView *v, bool unorm) {
    const uint8_t *z = v->set & VIEW_SWIZZLE ? v->swizzle : d->swizzle;
    for (ImageView *w = h->views; w; w = w->next)
        if (w->unorm == unorm && !memcmp(&w->v, v, sizeof *v) && !memcmp(w->swizzle, z, 4)) return &w->t;
    ImageView *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->v = *v;
    w->unorm = unorm;
    memcpy(w->swizzle, z, 4);
    GX2Texture *t = &w->t;
    t->surface = h->surface;
    Format f = format_of(v->set & VIEW_FORMAT ? v->format : d->format);
    t->surface.format = (GX2SurfaceFormat)(unorm ? f.gx2 & ~0x400u : f.gx2);
    uint32_t level, layer;
    image_level(h, v, &level, &layer);
    t->viewFirstMip = level;
    t->viewNumMips = v->set & VIEW_LEVELS && v->num_levels && v->num_levels <= h->shape.levels - level ? v->num_levels : h->shape.levels - level;
    t->viewFirstSlice = layer;
    t->viewNumSlices = v->set & VIEW_LAYERS && v->num_layers && v->num_layers <= h->surface.depth - layer ? v->num_layers : h->surface.depth - layer;
    if (v->set & VIEW_TARGET && v->target != h->desc.target) {
        gpu_warn("view of another kind, from and to", h->desc.target << 8 | v->target);
        if (v->target == TARGET_2D_ARRAY) t->surface.dim = GX2_SURFACE_DIM_TEXTURE_2D_ARRAY;
        else if (v->target == TARGET_CUBE) t->surface.dim = GX2_SURFACE_DIM_TEXTURE_CUBE;
    }
    uint32_t map = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t s = z[i] == 0 ? S0 : z[i] == 1 ? S1 : (z[i] - 2u) & 3;
        if (z[i] >= 2) {
            if (h->depth) s = s == 0 ? 0 : s == 3 ? S1 : S0;
            else if (f.swizzle & 2 && s != 3) s = s == 0 ? 2 : s == 2 ? 0 : s;
            if (f.swizzle && f.swizzle != 2 && s == 3) s = S1;
            if (f.swizzle & 4 && (s == 2 || (s == 1 && f.swizzle == 4))) s = S0;
        }
        map |= s << (24 - 8 * i);
    }
    t->compMap = map;
    GX2InitTextureRegs(t);                              // (which replaces "red everywhere", 0, by the usual: put ours in)
    t->regs[2] = (t->regs[2] & ~(0xFFFu << 16)) | (map >> 24 & 7) << 16 | (map >> 16 & 7) << 19 | (map >> 8 & 7) << 22 | (map & 7) << 25;
    w->next = h->views;
    h->views = w;
    return t;
}

bool image_color(Image *h, const TextureView *v, GX2ColorBuffer *b) {
    if (h->depth) { gpu_warn("a depth texture as a color target, format", h->desc.format); return false; }
    memset(b, 0, sizeof *b);
    b->surface = h->surface;
    if (v->set & VIEW_FORMAT) b->surface.format = (GX2SurfaceFormat)format_of(v->format).gx2;
    image_level(h, v, &b->viewMip, &b->viewFirstSlice);
    b->viewNumSlices = 1;
    GX2InitColorBufferRegs(b);
    return true;
}
bool image_depth(Image *h, const TextureView *v, GX2DepthBuffer *b) {
    if (!h->depth) { gpu_warn("a color texture as depth, format", h->desc.format); return false; }
    memset(b, 0, sizeof *b);
    b->surface = h->surface;
    image_level(h, v, &b->viewMip, &b->viewFirstSlice);
    b->viewNumSlices = 1;
    b->depthClear = 1.0f;
    if (h->coarse_on) { b->hiZPtr = h->coarse; b->hiZSize = h->coarse_size; }
    GX2InitDepthBufferRegs(b);
    if (h->coarse_on) GX2InitDepthBufferHiZEnable(b, TRUE);
    return true;
}
void GX2ExpandDepthBuffer(GX2DepthBuffer *b);            // (in the console's library, missing in wut's headers)
// ZLAU_HIZ=1: all, 2: only what isn't square (the screen's), 3: only what is (shadows): the chip also keeps the nearest and farthest depth of each 8x8 pixels, and leaves out whole blocks that are hidden. The picture is the same.
// The depth itself is packed then: shaders can only read it after GX2ExpandDepthBuffer. It is switched only at a clear, as the small table has to match.
void image_coarse(Image *h) {
    static int on = -1;
    if (on < 0) on = getenv("ZLAU_HIZ") ? atoi(getenv("ZLAU_HIZ")) : 1;
    h->coarse_on = false;
    if (!on || (on == 2 && h->desc.width == h->desc.height) || (on == 3 && h->desc.width != h->desc.height) || AB_OFF("hiz") || !h->depth || h->shape.levels != 1 || h->surface.depth != 1) return;
    if (!h->coarse) {
        static const TextureView whole;
        GX2DepthBuffer b;
        uint32_t size = 0, align = 0;
        if (!image_depth(h, &whole, &b)) return;
        GX2CalcDepthBufferHiZInfo(&b, &size, &align);
        void *p = size ? gpu_alloc_fast(size, -align) : NULL;     // (from the far end: they never move, and would split the room for the pictures)
        if (size && !p) p = gpu_alloc(size, align);
        printf("draw: coarse depth for %ux%u: %u bytes at %08x\n", (unsigned)h->desc.width, (unsigned)h->desc.height, (unsigned)size, (unsigned)p);
        if (!p) return;
        memset(p, 0, size);
        DCFlushRange(p, size);
        h->coarse = p; h->coarse_size = size;
    }
    h->coarse_on = true;
}
// ZLAU_TEST_UNPACK=1, at the start: does the chip keep to a picture of 1152x648 when it clears and unpacks it, whatever limits are set for drawing? Counts what changed in the memory behind it.
void unpack_test(void) {
    enum { W = 1152, H = 648, BEHIND = 0x60000, MARK = 0x5A5A5A5A };
    static const char *const how[4] = { "limits 1280x720, plain", "limits 1280x720, coarse depth", "its own limits, plain", "its own limits, coarse depth" };
    for (int k = 0; k < 4; k++) {
        bool own = k & 2, coarse = k & 1;
        TexShape s = { .width = W, .height = H, .depth = 1, .layers = 1, .levels = 1 };
        TexDesc e = { .target = TARGET_2D };
        GX2DepthBuffer b;
        memset(&b, 0, sizeof b);
        surface(&b.surface, &s, &e, 0x80E, (GX2SurfaceUse)(GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_DEPTH_BUFFER), GX2_TILE_MODE_DEFAULT);
        uint32_t n = b.surface.imageSize, size = 0, align = 0;
        uint32_t *m = gpu_alloc(n + BEHIND, b.surface.alignment), *z = NULL;
        b.surface.image = m;
        b.viewNumSlices = 1;
        b.depthClear = 1.0f;
        if (coarse) {
            GX2CalcDepthBufferHiZInfo(&b, &size, &align);
            z = gpu_alloc(size + BEHIND, align);
            b.hiZPtr = z; b.hiZSize = size;
        }
        if (!m || (coarse && !z)) { printf("unpack: no memory\n"); return; }
        for (uint32_t i = 0; i < (n + BEHIND) / 4; i++) m[i] = MARK;
        if (z) for (uint32_t i = 0; i < (size + BEHIND) / 4; i++) z[i] = i < size / 4 ? 0 : MARK;
        DCFlushRange(m, n + BEHIND);
        if (z) DCFlushRange(z, size + BEHIND);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU, m, n + BEHIND);
        GX2InitDepthBufferRegs(&b);
        if (coarse) GX2InitDepthBufferHiZEnable(&b, TRUE);
        for (int step = 0; step < 2; step++) {
            gpu_state();
            GX2SetViewport(0, 0, own ? W : 1280, own ? H : 720, 0, 1);
            GX2SetScissor(0, 0, own ? W : 1280, own ? H : 720);
            if (!step) GX2ClearDepthStencilEx(&b, 0.75f, 0, GX2_CLEAR_FLAGS_DEPTH); else GX2ExpandDepthBuffer(&b);
            GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE), NULL, 0xFFFFFFFF);
            GX2DrawDone();
            DCInvalidateRange(m, n + BEHIND);
            if (z) DCInvalidateRange(z, size + BEHIND);
            uint32_t in = 0, out = 0, last = 0, zout = 0;
            for (uint32_t i = 0; i < n / 4; i++) in += m[i] != MARK;
            for (uint32_t i = 0; i < BEHIND / 4; i++) { if (m[n / 4 + i] != MARK) { out++; last = 4 * i + 4; } if (z && z[size / 4 + i] != MARK) zout++; }
            printf("unpack: %s, %s: %u of %u numbers written in the picture, first %08x; behind it %u, up to %#x; behind the coarse depth %u\n", how[k], step ? "unpacked" : "cleared",
                   (unsigned)in, (unsigned)(n / 4), (unsigned)m[0], (unsigned)out, (unsigned)last, (unsigned)zout);
        }
        gpu_free(m);
        if (z) gpu_free(z);
    }
    gpu_state();
}
void image_unpack(Image *h) {
    static const TextureView whole;
    GX2DepthBuffer b;
    if (!h->packed) return;
    if (image_depth(h, &whole, &b)) GX2ExpandDepthBuffer(&b);    // (it keeps to the picture, whatever limits are set for drawing: unpack_test)
    h->packed = false;
    unpacked++; unpacked_pixels += h->desc.width * h->desc.height;
    dirty_depth = true;
    gpu_state();
}

// A part of a texture into a buffer of the game's: the GPU draws it into a picture in rows, and the game gets those. Waits for the GPU.
// Cemu can't get packed 11, 11 and 10 bit floats back from the GPU, so those go by way of 16 bit floats, which hold each of them exactly.
void image_to_buffer(const ImageRef *r, uint32_t address, uint32_t row) {
    Image *h = image_find(r->p.texture, false);
    if (!h || !address) return;
    uint32_t level, layer, bytes = h->shape.fmt->bytes;
    image_level(h, &r->p.view, &level, &layer);
    LevelShape l = tex_level(&h->shape, level);
    uint32_t x = (uint32_t)r->at[0], y = (uint32_t)r->at[1], w = r->size[0] > 0 ? (uint32_t)r->size[0] : l.width - x, n = r->size[1] > 0 ? (uint32_t)r->size[1] : l.height - y;
    if (h->depth || h->fmt != h->shape.fmt || h->shape.fmt->bw != 1 || r->at[2] || r->size[2] > 1) { gpu_warn("a texture of this kind copied to a buffer, format", h->desc.format); return; }
    const GX2Texture *t = image_texture(h, &h->desc, &r->p.view, true);
    bool packed = h->surface.format == GX2_SURFACE_FORMAT_FLOAT_R11_G11_B10;
    GX2ColorBuffer b;
    TexShape s = h->shape;
    s.width = w; s.height = n; s.depth = s.layers = s.levels = 1;
    TexDesc e = { .target = TARGET_2D };
    memset(&b, 0, sizeof b);
    surface(&b.surface, &s, &e, packed ? GX2_SURFACE_FORMAT_FLOAT_R16_G16_B16_A16 : (uint32_t)h->surface.format & ~0x400u,
            GX2_SURFACE_USE_COLOR_BUFFER | GX2_SURFACE_USE_TEXTURE, GX2_TILE_MODE_LINEAR_ALIGNED);
    uint8_t *m = b.surface.image = t ? gpu_alloc(b.surface.imageSize, b.surface.alignment) : NULL;
    if (!m) { gpu_warn("no memory for a copy, KiB", b.surface.imageSize >> 10); return; }
    b.viewNumSlices = 1;
    GX2InitColorBufferRegs(&b);
    DCInvalidateRange(m, b.surface.imageSize);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, m, b.surface.imageSize);
    image_flush();
    GX2SetColorBuffer(&b, GX2_RENDER_TARGET_0);
    draw_picture(&shader_show, t, (float[4]){ (float)x / l.width, (float)y / l.height, (float)(x + w) / l.width, (float)(y + n) / l.height }, (float[4]){ 0, 0, (float)w, (float)n }, false);
    GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, m, b.surface.imageSize);
    GX2DrawDone();
    DCInvalidateRange(m, b.surface.imageSize);
    if (!row) row = w * bytes;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *to = (uint8_t *)gptr(address) + i * row;
        if (!packed) { memcpy(to, m + i * b.surface.pitch * bytes, w * bytes); continue; }
        const uint8_t *from = m + i * b.surface.pitch * 8;
        for (uint32_t k = 0; k < w; k++, from += 8, to += 4) {  // both with the lowest byte first; red in the lowest 11 bits
            uint32_t c[3];
            for (int j = 0; j < 3; j++) { c[j] = (uint32_t)from[j * 2 + 1] << 8 | from[j * 2]; if (c[j] & 0x8000) c[j] = 0; }
            uint32_t v = c[0] >> 4 | c[1] >> 4 << 11 | c[2] >> 5 << 22;
            to[0] = (uint8_t)v; to[1] = (uint8_t)(v >> 8); to[2] = (uint8_t)(v >> 16); to[3] = (uint8_t)(v >> 24);
        }
    }
    static uint32_t told;
    if (told++ < 3) printf("draw: a texture copied to a buffer: %ux%u, format %#x, in the middle %08x\n", (unsigned)w, (unsigned)n, (unsigned)h->desc.format,
                           (unsigned)*(uint32_t *)((uint8_t *)gptr(address) + n / 2 * row + w / 2 * bytes));
    gpu_free(m);
}
// Pixels from a buffer of the game's (rows and layers that many bytes apart, 0: packed) into a part of a texture
void image_from_buffer(const ImageRef *r, uint32_t address, uint32_t row, uint32_t slice) {
    Image *h = image_find(r->p.texture, false);
    if (!h || !address) return;
    uint32_t level, layer, bw = h->shape.fmt->bw, bh = h->shape.fmt->bh, bytes = h->shape.fmt->bytes;
    image_level(h, &r->p.view, &level, &layer);
    LevelShape l = tex_level(&h->shape, level);
    Rows to = rows_of(h, level);
    uint32_t x = (uint32_t)r->at[0], y = (uint32_t)r->at[1], z = layer + (uint32_t)r->at[2];
    uint32_t w = r->size[0] > 0 ? (uint32_t)r->size[0] : l.width - x, n = r->size[1] > 0 ? (uint32_t)r->size[1] : l.height - y, d = r->size[2] > 0 ? (uint32_t)r->size[2] : 1;
    uint32_t wb = (w + bw - 1) / bw, hb = (n + bh - 1) / bh;
    if (!row) row = wb * bytes;
    if (!slice) slice = row * hb;
    if (h->target && !h->depth && h->fmt == h->shape.fmt && bw == 1) {  // it is in the GPU's own order: drawn into it, by way of a picture in rows
        GX2Texture t;
        GX2ColorBuffer b;
        TexShape s = h->shape;
        s.width = w; s.height = n; s.depth = s.layers = s.levels = 1;
        TexDesc e = { .target = TARGET_2D };
        memset(&t, 0, sizeof t);
        surface(&t.surface, &s, &e, (uint32_t)h->surface.format & ~0x400u, GX2_SURFACE_USE_TEXTURE, GX2_TILE_MODE_LINEAR_ALIGNED);
        TextureView v = r->p.view;
        if (!image_color(h, &v, &b)) return;
        b.surface.format = t.surface.format;            // (the numbers as they are, no sRGB)
        GX2InitColorBufferRegs(&b);
        if (d > 1 || r->at[2]) gpu_warn("buffer copied into layers of a target", d);
        uint8_t *m = t.surface.image = gpu_alloc(t.surface.imageSize, t.surface.alignment);
        if (!m) { gpu_warn("no memory for a copy, KiB", t.surface.imageSize >> 10); return; }
        for (uint32_t i = 0; i < hb; i++) memcpy(m + i * t.surface.pitch * bytes, (uint8_t *)gptr(address) + i * row, wb * bytes);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, m, t.surface.imageSize);
        t.viewNumMips = t.viewNumSlices = 1;
        t.compMap = SEL_MASK(0, 1, 2, 3);
        GX2InitTextureRegs(&t);
        GX2SetColorBuffer(&b, GX2_RENDER_TARGET_0);
        draw_picture(&shader_show, &t, (float[4]){ 0, 0, 1, 1 }, (float[4]){ (float)x, (float)y, (float)w, (float)n }, false);
        image_written(h);
        GX2DrawDone();
        gpu_free(m);
        return;
    }
    if (h->target || h->fmt != h->shape.fmt) { gpu_warn("buffer copied into a target or a decoded one, format", h->desc.format); return; }
    GX2DrawDone();
    for (uint32_t k = 0; k < d && z + k < h->surface.depth; k++)
        for (uint32_t i = 0; i < hb; i++)
            if (h->tiles) for (uint32_t j = 0; j < wb; j++) {
                uint32_t tx = x / bw + j, ty = y / bh + i;
                memcpy((uint8_t *)h->surface.image + to.offset + (z + k) * to.slice + ty / 8 * 8 * to.row + (tx / 8 * 64 + tile_place(tx, ty, bytes)) * bytes,
                       (uint8_t *)gptr(address) + k * slice + i * row + j * bytes, bytes);
            }
            else memcpy((uint8_t *)h->surface.image + to.offset + (z + k) * to.slice + (y / bh + i) * to.row + x / bw * bytes, (uint8_t *)gptr(address) + k * slice + i * row, wb * bytes);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, h->surface.image, h->bytes);
    h->gpu_wrote = true;                                // (what the game's memory has there doesn't count any more)
}

// ---- samplers

const GX2Sampler *sampler_find(const SamplerDesc *d) {
    static struct { SamplerDesc d; GX2Sampler s; bool used; } all[512];
    const uint32_t *w = (const uint32_t *)d;
    uint32_t hash = 0;
    for (uint32_t i = 0; i < sizeof *d / 4; i++) hash = (hash ^ w[i]) * 16777619u;
    hash ^= hash >> 13;
    for (uint32_t k = 0, at = hash % 512; k < 512; k++, at = (at + 1) % 512) {
        if (all[at].used && !memcmp(&all[at].d, d, sizeof *d)) return &all[at].s;
        if (all[at].used) continue;
        static const uint8_t wraps[8] = { GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_CLAMP_MODE_WRAP, GX2_TEX_CLAMP_MODE_MIRROR_ONCE, GX2_TEX_CLAMP_MODE_MIRROR_ONCE,
                                          GX2_TEX_CLAMP_MODE_MIRROR_ONCE, GX2_TEX_CLAMP_MODE_CLAMP_BORDER, GX2_TEX_CLAMP_MODE_MIRROR, GX2_TEX_CLAMP_MODE_CLAMP };
        GX2Sampler *s = &all[at].s;
        all[at].d = *d;
        all[at].used = true;
        GX2TexXYFilterMode mag = d->mag_filter & 1 ? GX2_TEX_XY_FILTER_MODE_LINEAR : GX2_TEX_XY_FILTER_MODE_POINT;
        GX2TexXYFilterMode min = d->min_filter & 1 ? GX2_TEX_XY_FILTER_MODE_LINEAR : GX2_TEX_XY_FILTER_MODE_POINT;
        GX2TexMipFilterMode mip = d->min_filter >= 4 ? GX2_TEX_MIP_FILTER_MODE_LINEAR : d->min_filter >= 2 ? GX2_TEX_MIP_FILTER_MODE_POINT : GX2_TEX_MIP_FILTER_MODE_NONE;
        GX2InitSampler(s, (GX2TexClampMode)wraps[d->wrap[0] & 7], mag);
        GX2InitSamplerClamping(s, (GX2TexClampMode)wraps[d->wrap[0] & 7], (GX2TexClampMode)wraps[d->wrap[1] & 7], (GX2TexClampMode)wraps[d->wrap[2] & 7]);
        GX2InitSamplerXYFilter(s, mag, min, d->max_anisotropy >= 4 ? GX2_TEX_ANISO_RATIO_4_TO_1 : d->max_anisotropy >= 2 ? GX2_TEX_ANISO_RATIO_2_TO_1 : GX2_TEX_ANISO_RATIO_NONE);
        GX2InitSamplerZMFilter(s, GX2_TEX_Z_FILTER_MODE_POINT, mip);
        float lo = d->lod_min > 0 ? d->lod_min < 14 ? d->lod_min : 14 : 0, hi = d->min_filter < 2 ? lo : d->lod_max < 14 ? d->lod_max : 14;
        GX2InitSamplerLOD(s, lo, hi > lo ? hi : lo, d->lod_bias > -32 && d->lod_bias < 31.9f ? d->lod_bias : 0);
        if (d->compare_mode) GX2InitSamplerDepthCompare(s, (GX2CompareFunction)((d->compare_func - 1) & 7));
        float b[4];
        memcpy(b, d->border, 16);
        GX2InitSamplerBorderType(s, b[0] >= 1 && b[3] >= 1 ? GX2_TEX_BORDER_TYPE_WHITE : b[3] >= 1 ? GX2_TEX_BORDER_TYPE_BLACK : GX2_TEX_BORDER_TYPE_TRANSPARENT_BLACK);
        return s;
    }
    gpu_warn("too many samplers", 512);
    return &all[0].s;
}

// ---- data the shaders read by address: 16 bytes at a time out of a texture 256 wide

typedef struct { GX2Texture t; GX2Sampler s; } Table;
static struct { GX2Texture **d[2]; uint32_t n[2], room[2]; } tiers[5];     // 1, 4, 16, 64, 256 rows; one set for every other frame
static uint32_t tier_rows(int t) { return 1u << 2 * t; }
void data_frame(void) { for (int t = 0; t < 5; t++) tiers[t].n[gpu_frame & 1] = 0; }
const GX2Texture *data_texture(uint32_t bytes, uint8_t **data) {
    int t = 0, half = gpu_frame & 1;
    while (t < 4 && bytes > tier_rows(t) * 4096) t++;
    if (tiers[t].n[half] == tiers[t].room[half]) {
        uint32_t more = t < 2 ? 64 : t < 3 ? 8 : t < 4 ? 4 : 1, room = tiers[t].room[half];
        GX2Texture **d = realloc(tiers[t].d[half], (room + more) * sizeof *d), *x;
        Table *all = calloc(more, sizeof *all);    // (they stay where they are: draw_wiiu.c keeps them)
        if (d) tiers[t].d[half] = d;
        if (!d || !all) { free(all); return NULL; }
        GX2Surface s = { .dim = GX2_SURFACE_DIM_TEXTURE_2D, .width = 256, .height = tier_rows(t) + 1, .depth = 1, .mipLevels = 1,   // the last row: see data_ready
                         .format = GX2_SURFACE_FORMAT_UINT_R32_G32_B32_A32, .use = GX2_SURFACE_USE_TEXTURE, .tileMode = GX2_TILE_MODE_LINEAR_ALIGNED };
        GX2CalcSurfaceSizeAndAlignment(&s);
        if (s.pitch != 256) gpu_warn("row length of a data texture", s.pitch);
        uint32_t each = UP(s.imageSize, s.alignment);
        uint8_t *m = gpu_alloc_near(each * more, s.alignment);
        if (!m) { free(all); return NULL; }
        for (uint32_t i = 0; i < more; i++) {
            x = d[room + i] = &all[i].t;
            x->surface = s;
            x->surface.image = m + i * each;
            x->viewNumMips = x->viewNumSlices = 1;
            x->compMap = SEL_MASK(0, 1, 2, 3);
            GX2InitTextureRegs(x);
            // Cemu 2.6 remembers which textures go together under a number made from their own numbers, about "the first x 128 + the second", and doesn't notice when two
            // pairs give the same. Then a text was drawn with the table of another one: gone, for as long as the menu was open. The sampler goes into that number
            // too, so there each table has its own. It says how small a picture may be used, and there is only one. The numbers have to be mixed up: Cemu counts its
            // textures upwards, and counting upwards here as well gives the same clashes at the same moments.
            static uint32_t number;
            GX2InitSampler(&all[i].s, GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_XY_FILTER_MODE_POINT);
            uint32_t v = ++number * 0x9E3779B9u;
            v = (v ^ v >> 15) * 0x2C1B3C6Du;
            if (!gpu_console) all[i].s.regs[1] = ((v ^ v >> 13) & 0xFFFFF) << 10;
            x->regs[2] = (x->regs[2] & ~(3u << 12)) | (gpu_console ? 0 : 2u << 12);     // byte order: as the game has it; Cemu always turns it
        }
        tiers[t].room[half] += more;
    }
    const GX2Texture *x = tiers[t].d[half][tiers[t].n[half]++];
    *data = x->surface.image;
    return x;
}
const GX2Sampler *data_sampler(const GX2Texture *x) { return &((const Table *)x)->s; }
void data_ready(const GX2Texture *x, uint32_t bytes) {
    uint32_t *p = x->surface.image;
    if (!gpu_console) {
        for (uint32_t i = 0; i < (bytes + 3) / 4; i++) p[i] = __builtin_bswap32(p[i]);
        // Cemu looks at a few places only to see whether a texture has changed: one row is different every time
        static uint32_t number;
        uint32_t *row = p + (x->surface.height - 1) * 1024;
        number++;
        for (uint32_t i = 0; i < 1024; i += 4) row[i] = number * 0x9E3779B9u + i;
        bytes = x->surface.imageSize;
    }
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, p, bytes);
}

void cube_print(const Image *h) {                       // for ZLAU_TRACE_VS: the average colour of each side and level of a cube map, in the game's memory and in our copy
    const uint8_t *from = gptr(h->address);
    uint32_t layer = (uint32_t)tex_layer_size(&h->shape);
    static uint8_t rows[256 * 256 * 4];
    for (uint32_t m = 0; m < h->shape.levels; m++) {
        LevelShape l = tex_level(&h->shape, m);
        Rows r = rows_of(h, m);
        uint32_t region[6] = { 0, 0, 0, l.wb, l.hb, 1 };
        if (l.wb > 256 || h->fmt->bytes != 4) return;
        for (uint32_t k = 0; k < h->shape.layers; k++) {
            uint32_t a[4] = { 0 }, b[4] = { 0 }, n = l.wb * l.hb;
            tex_copy_level((uint8_t *)from + k * layer + l.offset, rows, &h->shape, &l, region, l.wb * 4, n * 4, 1);
            const uint8_t *q = (const uint8_t *)h->surface.image + r.offset + k * r.slice;     // (right with ZLAU_ROWS only)
            for (uint32_t y = 0; y < l.hb; y++) for (uint32_t x = 0; x < l.wb; x++) for (int c = 0; c < 4; c++) { a[c] += rows[(y * l.wb + x) * 4 + (uint32_t)c]; b[c] += q[y * r.row + x * 4 + (uint32_t)c]; }
            printf(" cube %x level %u side %u: %u %u %u %u copy %u %u %u %u\n", (unsigned)h->address, (unsigned)m, (unsigned)k, (unsigned)(a[0] / n), (unsigned)(a[1] / n), (unsigned)(a[2] / n), (unsigned)(a[3] / n),
                   (unsigned)(b[0] / n), (unsigned)(b[1] / n), (unsigned)(b[2] / n), (unsigned)(b[3] / n));
        }
    }
}
