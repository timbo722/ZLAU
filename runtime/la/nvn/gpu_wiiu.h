// The Wii U side of the drawing: shared between gpu_, shaders_, textures_ and draw_wiiu.c. Everything here runs on the drawing thread.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
#include <coreinit/time.h>
#include "commands.h"
#include <gx2/clear.h>
#include <gx2/context.h>
#include <gx2/display.h>
#include <gx2/draw.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/registers.h>
#include <gx2/shaders.h>
#include <gx2/state.h>
#include <gx2/surface.h>
#include <gx2/swap.h>
#include <gx2/texture.h>
#include <gx2/utils.h>

#define SEL_MASK(x, y, z, w) ((uint32_t)(x) << 24 | (uint32_t)(y) << 16 | (uint32_t)(z) << 8 | (uint32_t)(w))
#define UP(n, to) (((n) + (to) - 1) & ~((uint32_t)(to) - 1))

// ---- gpu_wiiu.c
extern bool gpu_console;                    // a real Wii U, not Cemu: they differ in the byte order of some formats
extern uint32_t gpu_frame;
void *gpu_alloc(uint32_t size, uint32_t align);         // memory the GPU can read; NULL: none left
void *gpu_alloc_picture(uint32_t size, uint32_t align, bool rest);      // the same, but only from the pictures' own store. rest: also from the C library's memory, as long as enough stays there
void gpu_memory_say(void);                  // how much of the pictures' memory is free, and in how large a piece
void *gpu_alloc_fast(uint32_t size, uint32_t align);    // from the 32 MiB of fast memory; NULL: none left
void *gpu_alloc_near(uint32_t size, uint32_t align);    // from the 40 MiB that only the program on the screen has, else as gpu_alloc. Gone when the HOME Menu opens
void gpu_free(void *p);                                 // of any kind, once the GPU can't be using it any more
void *gpu_temp(uint32_t size, uint32_t align);          // for this frame only
void gpu_share(uint32_t vertex, uint32_t pixel);       // before a draw: the registers its shaders have
void gpu_state(void);                                   // our settings again, after GX2 functions that change them
// where the time goes, for the report: gpu_time(T_X) ends what ran since the last call
enum { T_OTHER, T_HASH, T_FILL, T_DATA, T_SWAP, T_BLOCKS, T_VERTICES, T_TEXTURES, T_DRAW, T_WAIT, T_PRESENT, T_N };
void gpu_time(int what);
void gpu_changed(void);                                 // the game's memory may be different now: copies and flushes of it don't count any more
void copies_forget(void);                               // draw_wiiu.c's part of that
void gpu_jammed(void);                                  // draw_wiiu.c: the graphics chip took much too long: look for the reason
uint32_t gpu_movie(uint32_t texture, const uint8_t *nv12, uint32_t w, uint32_t h);     // a movie's picture into the game's texture: which job that is
void gpu_warn(const char *what, uint32_t number);       // to the log, once for each kind

// ---- dark_wiiu.c: finds pictures that flicker (ZLAU_DARK)
bool dark_on(void);
void dark_note(const char *format, ...) __attribute__((format(printf, 1, 2)));      // what happens to a picture the GPU draws into: shown if this one flickers
void dark_picture(const GX2Texture *t, uint32_t number);

// ---- shaders_wiiu.c
typedef struct {                            // an entry of shaders.pak (tools/m6/pak.py). vs, ps: which of the parts
    uint64_t vs_hash, fs_hash;
    uint32_t vs, ps, flags, vs_attribs, vs_cbufs, fs_cbufs, fs_targets;
    uint8_t vs_textures, fs_textures, vs_storage, fs_scale, vs_gprs, vs_stack, ps_gprs, ps_stack;
    uint32_t vs_storage_read;
    uint8_t vs_cbuf[18], fs_cbuf[18];       // slot -> block of constants, or IN_TEXTURE | sampler
    uint8_t vs_texture[16], fs_texture[16]; // -> sampler
    uint8_t vs_scale1, vs_texture_slot1[3];
    uint16_t fs_handle[16];                 // where in the driver's constants the texture's handle would be
    uint32_t sun;                           // which part is the pixel shader for places where only the sun shines (~0: there is none)
    uint8_t sun_lamps;                      // and in which of the game's buffers of constants the lamps are
    uint8_t more_texture;                   // -> sampler, for picture number 16 (0: there is none), and its handle (tools/m6/more.py)
    uint16_t more_handle;
} PakEntry;
_Static_assert(sizeof(PakEntry) == 168, "PakEntry");
enum { NOT_USED = 0xFF, IN_TEXTURE = 0x80, PICTURES = 17 };
static inline uint32_t picture_unit(const PakEntry *e, uint32_t i) { return i < 16 ? e->fs_texture[i] : e->more_texture ? e->more_texture : NOT_USED; }
static inline uint32_t picture_index(const PakEntry *e, uint32_t i) { return ((i < 16 ? e->fs_handle[i] : e->more_handle) / 4u - 8) / 2; }      // which of the game's textures
typedef struct Shader {
    const PakEntry *e;
    GX2VertexShader *vs;
    GX2PixelShader *ps;
    const uint16_t *vs_block_size, *ps_block_size;      // 16 each: what the shader can read of each block of constants (0: not known)
    struct Shader *sun;
} Shader;
bool shaders_init(void);
void shaders_report(void);
Shader *shader_find(uint64_t vs, uint64_t ps);          // NULL: we don't have it
Shader *shader_sun(Shader *s);                          // the same for where only the sun shines; s itself if there is none
bool shaders_side(int k);                                // 1: from now on the ones of ZLAU_TWO, if there are any; 0: the usual ones
bool shader_same(const Shader *a, const Shader *b);
extern Shader shader_movie;                              // a movie's picture, from its two parts
extern Shader shader_show, shader_show_depth;           // our own: a picture onto the whole target
typedef struct { uint8_t stream, swap; uint16_t offset, size; } SwapField;   // Cemu only: values it wants in the other byte order
typedef struct {
    GX2FetchShader fetch;
    uint32_t streams;                       // which it reads
    uint32_t nswap;
    SwapField swap[16];
    uint32_t key[36];
    uint32_t nkey;
} Fetch;
const Fetch *fetch_find(const VertexAttribState *a, uint32_t n, const VertexStreamState *streams, uint32_t used);
const GX2FetchShader *fetch_show(void);

// ---- textures_wiiu.c
typedef struct Image {
    struct Image *next;
    TexDesc desc;
    TexShape shape;
    uint32_t address, size;                 // in the game's memory
    GX2Surface surface;
    uint32_t bytes;                         // of the surface, all levels
    const FormatInfo *fmt;                  // of the surface: the shape's, or RGBA8 for a kind the GPU can't read
    bool depth, target, gpu_wrote, filled, fast, tiles;
    uint64_t hash;
    uint32_t checked, changed, wrote_frame, used_frame;
    uint32_t letters;                       // the sheet of letters: how often it had been written when it was looked at last
    struct ImageView *views;
    void *coarse;                           // depth: the nearest and farthest of each 8x8 pixels (HiZ), or NULL
    uint32_t coarse_size;
    bool coarse_on, packed;                 // in use since the last clear; packed: has to be unpacked before a shader reads it
    bool shown;                             // one of the window's: what goes on the screen. part: where the last copy into it went
    int32_t part[4];
    bool old, stale, late;                  // as the target of copies that are put off: see "copies that can wait" in draw_wiiu.c
    uint8_t good, failed;                   // failed: how often its pixels couldn't be had
    uint32_t wrote_at;                      // see image_new
    struct Image *twin;                     // shares its place in memory with this one (images_twin); holds: what is there now is this one's
    volatile uint8_t loading;               // see ahead_wiiu.h: 1 while the helper fills it, 2 when it has. ahead: loaded for the map and not drawn yet
    bool ahead;
    bool holds, copied, every, early;       // copied: something is copied into it, every: used in two frames in a row since images_place looked last, early: loaded before it was needed
    uint32_t draws;                         // into it, since images_place looked last
} Image;
Image *image_find(uint32_t texture, bool as_target);    // for the game's NVNtexture; with its pixels, if the CPU gives them
bool copy_wanted(Image *h);                 // it is about to be read: makes the copy into it that was put off, if any. true: the GPU's settings are lost
const GX2Texture *copy_shown(Image *h, const int32_t at[4]);     // the picture that a copy into just this part of it comes from, if that was put off; or NULL
bool copy_rewrites(Image *h, bool whole);   // it is about to be drawn into; whole: nothing of it stays. The same
void copy_gone(const Image *h);             // it is thrown away
bool image_new(const Image *h);             // what was drawn into it last may still be on its way to memory: image_flush before it is read
bool image_take(Image *h);                  // it is about to be drawn into: the place is its own now. true: the GPU's settings are lost
bool image_check(Image *h);                 // it is about to be read: is it still there? The same
void image_part(Image *h);                  // it can't share its place any more
void image_written(Image *h);               // the GPU drew or copied into it
uint32_t fast_size(void);
void images_place(void);                    // between two frames: the fast memory for what is drawn into most
void image_level(const Image *h, const TextureView *v, uint32_t *level, uint32_t *layer);
const GX2Texture *image_texture(Image *h, const TexDesc *d, const TextureView *v, bool unorm);  // to read it in a shader. unorm: no sRGB
bool image_color(Image *h, const TextureView *v, GX2ColorBuffer *out);
bool image_depth(Image *h, const TextureView *v, GX2DepthBuffer *out);
void image_coarse(Image *h);                // before it is cleared
void image_unpack(Image *h);                // before a shader reads it (everything set for the next draw is lost)
void unpack_test(void);
void image_flush(void);                     // after drawing, before reading what was drawn
const GX2Sampler *sampler_find(const SamplerDesc *d);
const GX2Texture *data_texture(uint32_t bytes, uint8_t **data);   // 256 wide, 16 bytes each: to be filled, then data_ready()
const GX2Sampler *data_sampler(const GX2Texture *x);
void data_ready(const GX2Texture *t, uint32_t bytes);
void data_frame(void);
void image_from_buffer(const ImageRef *r, uint32_t address, uint32_t row, uint32_t slice);
void image_to_buffer(const ImageRef *r, uint32_t address, uint32_t row);
bool gpu_has_room(uint32_t size);            // for one piece of that size
typedef struct { uint32_t from, to; } GpuPiece;
uint32_t gpu_pieces(GpuPiece *out, uint32_t max, uint32_t *from, uint32_t *to);
void gpu_make_room(uint32_t size);           // from any thread but the drawing one: gives pictures up until there is
void images_room(uint32_t size);
void images_gone(uint32_t from, uint32_t size);
void images_touched(uint32_t texture);
void images_report(void);
void loads_part(uint32_t bytes, OSTime from);            // ZLAU_LOADS: what is loaded while the game waits
void loads_frame(void);
Image *image_number(uint32_t n);              // the n-th that the GPU draws into: to look at them

// ---- draw_wiiu.c
void draw_reset(void);                      // nothing is set any more
// t from the corner uv[0], uv[1] to uv[2], uv[3] into the target that is set, at to: x, y, width, height
void draw_over(const GX2Texture *t, const float uv[4], const float to[4]);        // colors already multiplied by their alpha, laid over what is there
void counter_draw(void);                       // counter_wiiu.c: frames per second, if the settings want it
void draw_picture(Shader *s, const GX2Texture *t, const float uv[4], const float to[4], bool linear);
void gpu_save(const GX2Texture *t, const float part[4], const char *name);
void gpu_flush(const void *p, uint32_t size, GX2InvalidateMode what);   // what the CPU wrote there: out of its cache. Once per list
