/*
 * nvn.h - shared definitions for the NVN implementation (runtime/nvn/).
 *
 * NVN is the Switch's graphics API. Every NVN object (NVNtexture, NVNqueue, ...) is a block of
 * memory the game allocates with a fixed size, and only NVN functions look inside it. Since we
 * implement those functions, we choose what goes inside: each object below is a C type that
 * we place directly in the game's memory (the compiler checks that it fits). So a pointer the
 * game passes us, e.g. NVNtexture *, becomes `Texture *t = gptr(c->x[0])`.
 *
 * The GPU uses the game's own addresses: a memory pool's "GPU address" is just where it is in
 * the game's memory, so buffers, textures and shaders can all be read with gptr().
 *
 * From ZLAA (Copyright (c) 2026 timbo722, MIT: see licenses/ZLAA-LICENSE).
 * Changed for ZLAU: byte order; the command records are our own (commands.h), as is the drawing.
 */
#ifndef NVN_H
#define NVN_H

#include "hle.h"
#include "guest_memory.h"
#include <stdint.h>
#include <string.h>

typedef struct { const char *name; HleFunc fn; } NvnEntry;
#define NVN_ENTRY(fn) { #fn, fn }

/* one table per group of NVN functions, each ending with { NULL, NULL } */
extern const NvnEntry nvn_device_functions[];   /* device.c: device, queue, sync, event */
extern const NvnEntry nvn_memory_functions[];   /* memory.c: memory pools, buffers */
extern const NvnEntry nvn_texture_functions[];  /* texture.c: textures, views, samplers, pools */
extern const NvnEntry nvn_state_functions[];    /* state.c: small state objects, programs, window */
extern const NvnEntry nvn_command_functions[];  /* cmdbuf.c: command buffers */

void nvn_init(void);
void nvn_get_proc_address(CPU *c);
extern int nvn_trace;                           /* LAA_TRACE_NVN: 1 = calls, 2 = also executed commands */
/* for functions that need no work: return nothing, true, or 0 */
void nvn_nothing(CPU *c);
void nvn_true(CPU *c);
void nvn_zero(CPU *c);

/* ---- what a function is given and returns, as on the Switch ---- */
#define ARG(i)   (c->x[i])
#define ARGF(i)  v_getf32(&c->v[i], 0)               /* float arguments arrive in s0, s1, ... */
#define RET(v)   (c->x[0] = (uint64_t)(v))
static inline void ret_float(CPU *c, float f) { uint32_t w; memcpy(&w, &f, 4); v_set32(&c->v[0], w); }

/* ---- reaching the game's memory from C ---- */
static inline void *gptr(uint64_t addr) { return guest_mem + (uint32_t)addr; }
static inline void g_stf(uint64_t a, float f) { uint32_t w; memcpy(&w, &f, 4); g_st32(a, w); }
static inline const char *guest_str(uint64_t addr) {
    if (!addr || addr >= guest_mem_size) return NULL;
    const char *s = gptr(addr);
    return memchr(s, 0, 256) ? s : NULL;
}

#define FITS(type, nvn_size) _Static_assert(sizeof(type) <= (nvn_size), #type " must fit in " #nvn_size " bytes")

/* ================================================================ objects ================ */

typedef struct {                    /* NVNqueueBuilder (64 bytes) */
    uint64_t device;
    uint32_t flags, command_size, compute_size, control_size;
    uint64_t memory, memory_size;   /* queue memory the game gives us (unused) */
    uint32_t flush_threshold, priority;
} QueueBuilder;
FITS(QueueBuilder, 64);

typedef struct {                    /* NVNmemoryPoolBuilder (64) */
    uint64_t device;
    uint32_t flags, pad;
    uint64_t storage, size;         /* the game address and size of the pool's memory */
} MemoryPoolBuilder;
FITS(MemoryPoolBuilder, 64);

typedef struct {                    /* NVNmemoryPool (256) */
    uint64_t storage, size;
    uint32_t flags;
} MemoryPool;
FITS(MemoryPool, 256);

typedef struct {                    /* NVNbufferBuilder (64) */
    uint64_t device, pool, offset, size;
} BufferBuilder;
FITS(BufferBuilder, 64);

typedef struct {                    /* NVNbuffer (48) */
    uint64_t address;               /* == pool storage + offset */
    uint64_t pool, offset, size;
    uint64_t debug_id;
} Buffer;
FITS(Buffer, 48);

/* What a texture is: the fields NVNtextureBuilder sets. */
typedef struct {
    uint32_t flags, target, width, height, depth, levels, format, samples;
    uint8_t  swizzle[4];
    uint32_t depth_stencil_mode;
    uint64_t stride;                /* bytes from one row to the next, if the rows simply follow each other */
    uint64_t pool, offset;          /* storage: NVNmemoryPool * and offset in it */
    uint32_t block_height_log2;     /* how high the blocks are that the pixels are arranged in, or ~0 = as NVN chooses */
    uint32_t pad;
} TexDesc;

typedef struct {                    /* NVNtextureBuilder (128) */
    uint64_t device;
    TexDesc  d;
    uint64_t packaged_data;
    uint32_t gl_name;
} TextureBuilder;
FITS(TextureBuilder, 128);

typedef struct {                    /* NVNtexture (192) */
    TexDesc  d;
    uint64_t address;               /* the game address of the pixels */
    uint64_t storage_size;
    uint64_t debug_id;
} Texture;
FITS(Texture, 192);

enum {                              /* TextureView.set: which fields override the texture's */
    VIEW_LEVELS = 1, VIEW_LAYERS = 2, VIEW_FORMAT = 4, VIEW_SWIZZLE = 8, VIEW_DS_MODE = 16, VIEW_TARGET = 32,
};
typedef struct {                    /* NVNtextureView (40) */
    uint32_t set;
    uint16_t base_level, num_levels, min_layer, num_layers;
    uint32_t format, target, depth_stencil_mode;
    uint8_t  swizzle[4];
} TextureView;
FITS(TextureView, 40);

typedef struct {
    uint8_t  min_filter, mag_filter, wrap[3], compare_mode, compare_func, reduction;
    float    lod_min, lod_max, lod_bias, max_anisotropy, lod_snap;
    uint32_t border[4];             /* float, int or uint bits depending on which setter */
} SamplerDesc;

typedef struct {                    /* NVNsamplerBuilder (96) */
    uint64_t device;
    SamplerDesc s;
} SamplerBuilder;
FITS(SamplerBuilder, 96);

typedef struct {                    /* NVNsampler (96) */
    SamplerDesc s;
    uint64_t debug_id;
} Sampler;
FITS(Sampler, 96);

/* Texture and sampler pools: tables the game picks entries from by number (texture handles are
 * texture number | sampler number << 20; a sampler = filtering settings). We keep the entries in our own memory. */
typedef struct {
    uint64_t texture;               /* the game's NVNtexture *, 0 = empty */
    TextureView view;               /* view.set == 0: the whole texture */
} TexturePoolEntry;

typedef struct {                    /* NVNtexturePool / NVNsamplerPool (32) */
    void    *entries;               /* our own array: TexturePoolEntry[] or SamplerDesc[] */
    uint64_t pool, offset;
    uint32_t count;
} DescriptorPool;
FITS(DescriptorPool, 32);

typedef struct {                    /* NVNprogram (192) */
    uint64_t code[6];               /* per stage: GPU address of the compiled shader */
    uint64_t control[6];            /* per shader: the game address of its control section */
    uint64_t hash[6];               /* per stage: which shader it is (shader_hash) */
    uint32_t stages;                /* bit per stage: STAGE_VERTEX, ... */
} Program;
FITS(Program, 192);
enum { STAGE_VERTEX, STAGE_FRAGMENT, STAGE_GEOMETRY, STAGE_TESS_CONTROL, STAGE_TESS_EVAL, STAGE_COMPUTE };

typedef struct {                    /* NVNwindowBuilder (64) */
    uint64_t device, native_window;
    uint64_t textures;              /* an array of NVNtexture * in the game's memory */
    uint32_t num_textures, present_interval, num_active;
} WindowBuilder;
FITS(WindowBuilder, 64);

typedef struct {                    /* NVNwindow (384) */
    uint64_t textures[8];
    uint64_t native_window;
    uint32_t num_textures, num_active, present_interval, next;
    int32_t  crop[4];
} Window;
FITS(Window, 384);

typedef struct {                    /* NVNsync (64) */
    uint32_t signaled;
    uint32_t pad;
    uint64_t serial;                 /* with a renderer: the batch of GPU work that sets it when done (0: none) */
} Sync;
FITS(Sync, 64);

typedef struct {                    /* NVNeventBuilder (32) */
    uint64_t pool, offset;
} EventBuilder;
FITS(EventBuilder, 32);

typedef struct {                    /* NVNevent (64): a u32 in a memory pool */
    uint64_t address, pool, offset;
} Event;
FITS(Event, 64);

typedef struct {                    /* NVNcommandBuffer (160) */
    uint64_t self;                  /* its own game address (for the memory callback) */
    uint64_t mem, size, used;       /* current command memory chunk */
    uint64_t callback, callback_data;
    uint64_t control_size;
    uint32_t recording;
    uint64_t start, from;           /* of the list being recorded: where it starts; where it starts in this chunk */
    uint32_t count, room;           /* words of records so far, and space for them */
    uint32_t *cmds;                 /* the records (commands.h) */
} CommandBuffer;
FITS(CommandBuffer, 160);

/* Small objects for how to draw (put to use with nvnCommandBufferBind*State); parts of bytes keep them small:
 * `uint8_t target : 3` uses 3 bits of a byte. The numbers in the comments are NVN's. */
typedef struct {
    uint8_t target : 3, overlap : 2, premultiplied_src : 1, normalized_dst : 1;
    uint8_t src_color, dst_color, src_alpha, dst_alpha;   /* NVNblendFunc: ZERO = 1, ONE = 2, ... */
    uint8_t eq_color, eq_alpha;                           /* NVNblendEquation: ADD = 1, ... */
    uint8_t advanced_mode;
} BlendState;
FITS(BlendState, 8);
typedef struct { uint8_t blend_enable, logic_op, alpha_test, pad; } ColorState;
typedef struct {
    uint8_t  depth_test : 1, depth_write : 1, stencil_test : 1;
    uint8_t  depth_func;            /* NVNdepthFunc: NEVER = 1, LESS = 2, ... ALWAYS = 8 */
    uint8_t  stencil_func[2];       /* front, back */
    uint16_t stencil_ops[2];        /* front, back: fail | depth fail << 4 | depth pass << 8 */
} DepthStencilState;
FITS(DepthStencilState, 8);
typedef struct {
    uint8_t  enable, alpha_to_coverage, alpha_to_coverage_dither, coverage_to_color, coverage_to_color_output;
    uint8_t  coverage_modulation_mode, sample_locations_enable, sample_locations_grid_enable;
    uint32_t samples, raster_samples;
} MultisampleState;
FITS(MultisampleState, 24);
typedef struct { uint8_t cull_face, front_face, polygon_mode, offset_enables; } PolygonState;
typedef struct { uint32_t format : 8, stream : 5, offset : 19; } VertexAttribState;
FITS(VertexAttribState, 4);
typedef struct { uint32_t stride, divisor; } VertexStreamState;

static inline MemoryPool *pool_of(uint64_t guest) { return gptr(guest); }
/* The memory pool holding a game address: 1 and where/how big it is, or 0 */
int nvn_pool_find(uint64_t address, uint64_t *storage, uint64_t *size);
static inline uint64_t pool_address(uint64_t pool, uint64_t offset) {
    return pool ? pool_of(pool)->storage + offset : 0;
}

/* ================================================================ texture layout ========= */

typedef struct {
    uint8_t bytes;                  /* bytes for each block (for each pixel if it isn't compressed) */
    uint8_t bw, bh;                 /* block size in pixels (4x4 for BC formats, varies for ASTC) */
    uint8_t kind;                   /* FORMAT_COLOR, ... */
} FormatInfo;
enum { FORMAT_COLOR, FORMAT_DEPTH, FORMAT_STENCIL, FORMAT_DEPTH_STENCIL, FORMAT_COMPRESSED };
const FormatInfo *nvn_format(uint32_t format);

enum {                              /* NVNtextureTarget */
    TARGET_1D, TARGET_2D, TARGET_3D, TARGET_1D_ARRAY, TARGET_2D_ARRAY, TARGET_2D_MS, TARGET_2D_MS_ARRAY,
    TARGET_RECTANGLE, TARGET_CUBE, TARGET_CUBE_ARRAY, TARGET_BUFFER,
};
enum { TEXTURE_FLAG_LINEAR = 0x10 }; /* NVNtextureFlags: stored row after row (of `stride` bytes) */
enum { TEXTURE_FLAG_COMPRESSIBLE = 0x8 }; /* stored in the chip's own packed way: only for pictures it draws into, never filled by the processor */

typedef struct {                    /* a texture's size in pixels, for working out its layout */
    const FormatInfo *fmt;
    uint32_t width, height, depth, layers, levels;
    uint32_t block_height_log2, block_depth_log2;   /* of level 0 */
} TexShape;

typedef struct {                    /* one of the sizes a texture is stored in, of one layer */
    uint64_t offset, size;          /* bytes, from the start of the layer */
    uint32_t width, height, depth;  /* in pixels */
    uint32_t wb, hb;                /* in blocks (= pixels unless compressed) */
    uint32_t bh, bd;                /* how many pieces of 64 bytes x 8 rows lie above each other in a tile (as a power of two) / how deep a tile is */
} LevelShape;

void tex_shape(const TexDesc *d, TexShape *s);
LevelShape tex_level(const TexShape *s, uint32_t level);
uint64_t tex_layer_size(const TexShape *s);
uint64_t texture_storage_size(const TexDesc *d);
uint32_t texture_storage_alignment(const TexDesc *d);
/* copy (part of) one size, arranged in tiles, to or from memory where the rows follow each other; which part, in blocks: x, y, z, w, h, d */
void tex_copy_level(uint8_t *tiled, uint8_t *linear, const TexShape *s, const LevelShape *l,
                    const uint32_t region[6], uint64_t row_pitch, uint64_t slice_pitch, int to_linear);

/* ================================================================ running things ======== */

void nvn_execute(uint64_t handle);   /* cmdbuf.c: a finished command list was sent to the GPU */
void nvn_present(const Window *w, uint64_t texture);   /* present.c: a frame is finished */
void test_slow(int what);                                /* present.c: ZLAU_TEST_PACE */
uint64_t nvn_frame_count(void);      /* frames presented so far */
uint64_t nvn_gpu_ticks(void);        /* GPU timestamp counter, in units of 625/384 ns */

#endif
