// The thread that does all the drawing (GX2 wants everything from one core), its memory, and showing the finished picture.
// The order in which GX2 is set up is the one of wut's own examples (whb/gfx).
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "gpu_wiiu.h"
#include "guest_memory.h"
#include "kernel.h"
#include "loading.h"
#include "main_wiiu.h"
#include "timing.h"
#include <gx2/displaylist.h>
#include <coreinit/condition.h>
#include <coreinit/cache.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/memexpheap.h>
#include <coreinit/memfrmheap.h>
#include <coreinit/memheap.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

bool gpu_console;
uint32_t gpu_frame = 1000;                              // (so that "long ago" is never negative)
static GX2ContextState *context;
static GX2ColorBuffer screen;                           // 1280x720: from here to the TV and the GamePad
static GX2Texture screen_texture;
static bool ready, failed;
static volatile bool begun;
static bool jobs_look(void);
void gpu_begin(void);

// ---- memory

static MEMHeapHandle fast;
static uint32_t fast_from, fast_to;
// Pictures have a store of their own: large ones from its beginning, small ones from its end. In the C library's memory the small ones lay everywhere, and after a
// few changes of the resolution or visits to the pause menu there was no room for one of 7 MiB, with 80 MiB free in small pieces (seen in Cemu, 28 Dec 2026).
// What doesn't fit goes to the C library as before. ZLAU_PICTURES: MiB to leave to the C library; 0: no such store.
#define LARGE (1u << 20)
static MEMHeapHandle pictures;
static uint32_t pictures_from, pictures_to;
static volatile uint32_t pictures_missed;
static void pictures_start(void) {
    static volatile uint32_t begun_;
    static volatile bool done_;
    if (os_swap(&begun_, 1)) { while (!done_) OSSleepTicks(OSMillisecondsToTicks(1)); return; }
    uint32_t leave = (uint32_t)(getenv("ZLAU_PICTURES") ? atoi(getenv("ZLAU_PICTURES")) : 40) << 20, all = 512u << 20;
    void *m = NULL;
    if (leave) {
        while (all && !(m = memalign(256, all))) all -= 1u << 20;
        free(m);
        m = all > leave + (32u << 20) ? memalign(256, all -= leave) : NULL;
    }
    if (m) { pictures = MEMCreateExpHeapEx(m, all, MEM_HEAP_FLAG_USE_LOCK); pictures_from = (uint32_t)m; pictures_to = pictures_from + all; }
    printf("draw: %u MiB for pictures, %u left to the rest\n", (unsigned)(pictures ? all >> 20 : 0), (unsigned)(leave >> 20));
    done_ = true;
}
void *gpu_alloc(uint32_t size, uint32_t align) {
    static bool started;
    if (!started) { pictures_start(); started = true; }
    if (align < 256) align = 256;
    size = UP(size, 256);
    void *p = pictures ? MEMAllocFromExpHeapEx(pictures, size, size >= LARGE ? (int)align : -(int)align) : NULL;
    if (p) return p;
    if (pictures) os_add(&pictures_missed, 1);
    return memalign(align, size);
}
// What the game draws with must not eat up the C library's memory: the lists of commands come from there, and the room to read and order a texture. When the store was
// full everything went there without a word, long before the pictures of the old resolution made way (seen in Cemu, 28 Dec 2026: 198 MiB of targets instead of about
// 106, then textures that stayed empty, and the end of the game). ZLAU_SPILL=1: as it was.
void *gpu_alloc_picture(uint32_t size, uint32_t align, bool rest) {
    static int spill = -1;
    if (spill < 0) spill = getenv("ZLAU_SPILL") && atoi(getenv("ZLAU_SPILL"));
    if (!pictures || spill) return gpu_alloc(size, align);
    if (align < 256) align = 256;
    size = UP(size, 256);
    void *p = MEMAllocFromExpHeapEx(pictures, size, size >= LARGE ? (int)align : -(int)align);
    if (p || !rest) return p;
    if (!(p = memalign(align, size))) return NULL;
    if (os_memory_left(16u << 20)) { os_add(&pictures_missed, 1); return p; }
    free(p);
    return NULL;
}
bool gpu_has_room(uint32_t size) {                      // in one piece
    if (pictures) return MEMGetAllocatableSizeForExpHeapEx(pictures, 256) >= size;
    return os_memory_left(size);
}
// Every piece handed out from the pictures' store, in no order. Returns how many (at most max), or 0: no store, or more than that.
typedef struct { GpuPiece *out; uint32_t n, max; } Pieces;
static void piece_seen(void *block, MEMHeapHandle heap, void *context) {
    (void)heap;
    Pieces *p = context;
    if (p->n < p->max) p->out[p->n] = (GpuPiece){ (uint32_t)block, (uint32_t)block + MEMGetSizeForMBlockExpHeap(block) };
    p->n++;
}
uint32_t gpu_pieces(GpuPiece *out, uint32_t max, uint32_t *from, uint32_t *to) {
    if (!pictures) return 0;
    Pieces p = { out, 0, max };
    MEMVisitAllocatedForExpHeap(pictures, piece_seen, &p);
    *from = pictures_from + 0x100; *to = pictures_to;
    return p.n > max ? 0 : p.n;
}
void gpu_memory_say(void) {
    if (pictures) printf("draw: pictures' memory: %u KiB free, %u in one piece; %u requests went elsewhere\n", (unsigned)(MEMGetTotalFreeSizeForExpHeap(pictures) >> 10),
                         (unsigned)(MEMGetAllocatableSizeForExpHeapEx(pictures, 256) >> 10), (unsigned)pictures_missed);
    if (getenv("ZLAU_HEAPS") && atoi(getenv("ZLAU_HEAPS")) == 2) {              // tests only: for a moment nobody else gets any
        uint32_t n = 256;
        while (n && !os_memory_left(n << 18)) n--;
        printf("heap: %u KiB in one piece are left besides the pictures\n", (unsigned)(n << 8));
    }
}
void *gpu_alloc_fast(uint32_t size, uint32_t align) { return fast ? MEMAllocFromExpHeapEx(fast, UP(size, 256), (int)align) : NULL; }
uint32_t fast_size(void) { return fast_to - fast_from; }
static MEMHeapHandle near;
static uint32_t near_from, near_to;
void *gpu_alloc_near(uint32_t size, uint32_t align) {
    static bool tried;
    if (!tried) {
        tried = true;
        MEMHeapHandle base = MEMGetBaseHeapHandle(MEM_BASE_HEAP_FG);
        uint32_t all = base ? MEMGetAllocatableSizeForFrmHeapEx(base, 256) : 0;
        void *m = all ? MEMAllocFromFrmHeapEx(base, all, 256) : NULL;
        if (m) { near = MEMCreateExpHeapEx(m, all, 0); near_from = (uint32_t)m; near_to = near_from + all; }
        printf("draw: %u KiB of memory for the program on the screen\n", (unsigned)(m ? all >> 10 : 0));
    }
    void *p = near ? MEMAllocFromExpHeapEx(near, UP(size, 256), align < 256 ? 256 : (int)align) : NULL;
    return p ? p : gpu_alloc(size, align);
}
void gpu_free(void *p) {
    if ((uint32_t)p >= pictures_from && (uint32_t)p < pictures_to) MEMFreeToExpHeap(pictures, p); else
    if ((uint32_t)p >= near_from && (uint32_t)p < near_to) MEMFreeToExpHeap(near, p); else
    if ((uint32_t)p >= fast_from && (uint32_t)p < fast_to) MEMFreeToExpHeap(fast, p); else free(p);
}
static uint8_t *temp;
static uint32_t temp_used;
#define TEMP (4u << 20)
void *gpu_temp(uint32_t size, uint32_t align) {         // two halves, for every other frame
    uint32_t at = UP(temp_used, align);
    if (at + size > TEMP) {
        if (size > TEMP) return NULL;
        GX2DrawDone();
        copies_forget();
        at = 0;
    }
    temp_used = at + size;
    return temp + (gpu_frame & 1) * TEMP + at;
}

static uint32_t times[T_N];
void gpu_time(int what) {
    static uint32_t last;
    uint32_t now = OSGetTick();
    times[what] += now - last;
    last = now;
}
static void times_report(uint32_t frames) {
    static const char *const names[T_N] = { "other", "hash", "fill", "data", "swap", "blocks", "vertices", "textures", "draw", "wait", "show" };
    printf("draw: ms per frame:");
    for (int i = 0; i < T_N; i++) { printf(" %s %.1f", names[i], (double)OSTicksToMicroseconds((OSTime)times[i]) / 1000 / frames); times[i] = 0; }
    printf("\n");
}
void gpu_warn(const char *what, uint32_t number) {
    static struct { const char *what; uint32_t number; } told[200];
    static uint32_t n;
    for (uint32_t i = 0; i < n; i++) if (told[i].what == what && told[i].number == number) return;
    if (n == 200) return;
    told[n].what = what; told[n++].number = number;
    fprintf(stderr, "draw: %s: %#x\n", what, (unsigned)number);
}

static uint32_t flushed[4096][2];
static uint32_t flushed_n;
static void flush_start(void) { if (flushed_n) memset(flushed, 0, sizeof flushed); flushed_n = 0; }
void gpu_changed(void) { flush_start(); copies_forget(); }
void gpu_flush(const void *p, uint32_t size, GX2InvalidateMode what) {
    uint32_t a = (uint32_t)p, h = (a >> 4 ^ a >> 14) & 4095;
    for (uint32_t k = 0; k < 16; k++, h = (h + 1) & 4095) {
        if (flushed[h][0] == a && flushed[h][1] >= size) return;
        if (flushed[h][0] && flushed[h][0] != a) continue;
        flushed[h][0] = a; flushed[h][1] = size;
        flushed_n++;
        break;
    }
    GX2Invalidate(what, (void *)p, size);
}

// ---- setting up

// The chip's registers are shared out between vertices and pixels. How many a program gets decides how many groups of 64 are on their way at once, and while one waits for memory
// the others go on. The big shaders for light have about 20: with 168 registers for pixels 8 groups, with 224 11. A few vertex shaders need up to 80, so it changes on the way.
static const uint8_t shares[3][2] = { { 80, 168 }, { 24, 224 }, { 128, 120 } };        // the usual, light, depth only
static int share, shares_on = -1;
uint32_t gpu_shares;                                    // how often it changed, for the report
static void share_set(void) { GX2SetShaderModeEx(GX2_SHADER_MODE_UNIFORM_BLOCK, shares[share][0], 0x40, 0, 0, shares[share][1], 0xC0); }
void gpu_share(uint32_t vertex, uint32_t pixel) {       // before a draw: the registers its shaders have
    if (shares_on < 0) shares_on = getenv("ZLAU_SHARES") ? atoi(getenv("ZLAU_SHARES")) : 2;      // 0: always the usual; 1: more pixels for light; 2: also more vertices for depth
    int to = 0;
    if (shares_on > 1 && pixel <= 4 && vertex <= shares[2][0]) to = 2;
    else if (shares_on && pixel > 4 && vertex <= shares[1][0] && pixel <= shares[1][1]) to = 1;       // (with 24 for vertices, shadows and depth take half as long again)
    if (to == share) return;
    // Everything that is on its way has to be done first: the pixels, the vertices, then the whole chip
    static uint32_t wait[8] __attribute__((aligned(64)));
    if (!wait[0]) {
        const uint32_t w[8] = { 0xC0004600, 0x410, 0xC0004600, 0x40F, 0xC0016800, 0x10, 0x28000, 0x80000000 };
        memcpy(wait, w, sizeof w);
        DCFlushRange(wait, sizeof wait);
    }
    if (gpu_console) GX2DirectCallDisplayList(wait, sizeof wait);
    share = to;
    gpu_shares++;
    share_set();
}
void gpu_state(void) {
    GX2SetContextState(context);
    share_set();
    GX2SetRasterizerClipControlHalfZ(TRUE, TRUE, TRUE);
    draw_reset();
}

static bool start(void) {
    // Cemu gives programs about 100 MiB more than the console does
    extern uint32_t own_total;
    gpu_console = own_total < 960u << 20;
    printf("draw: this is %s (%u MiB)\n", gpu_console ? "a Wii U" : "Cemu", (unsigned)(own_total >> 20));
    uint32_t pool = 4u << 20;
    void *commands = gpu_alloc(pool, 256);                  // (ordinary memory for these two, as in wut's examples: only pictures go near)
    temp = gpu_alloc(2 * TEMP, 256);
    context = gpu_alloc(sizeof *context, 256);
    if (!commands || !temp || !context) return false;
    uint32_t init[] = { GX2_INIT_CMD_BUF_BASE, (uint32_t)commands, GX2_INIT_CMD_BUF_POOL_SIZE, pool, GX2_INIT_ARGC, 0, GX2_INIT_ARGV, 0, GX2_INIT_END };
    GX2Init(init);
    memset(context, 0, sizeof *context);
    GX2SetupContextStateEx(context, TRUE);
    GX2SetContextState(context);

    MEMHeapHandle base = MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM1);
    uint32_t size = MEMGetAllocatableSizeForFrmHeapEx(base, 256);
    void *m = size ? MEMAllocFromFrmHeapEx(base, size, 256) : NULL;
    if (m) { fast = MEMCreateExpHeapEx(m, size, 0); fast_from = (uint32_t)m; fast_to = fast_from + size; }
    printf("draw: %u KiB of fast memory\n", (unsigned)(m ? size >> 10 : 0));

    uint32_t n, unused;
    GX2TVRenderMode tv = GX2_TV_RENDER_MODE_WIDE_720P;
    GX2CalcTVSize(tv, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8, GX2_BUFFERING_MODE_DOUBLE, &n, &unused);
    void *p = gpu_alloc_near(n, GX2_SCAN_BUFFER_ALIGNMENT);
    if (!p) return false;
    memset(p, 0, n);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, p, n);
    GX2SetTVBuffer(p, n, tv, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8, GX2_BUFFERING_MODE_DOUBLE);
    GX2SetTVScale(1280, 720);
    GX2DrcRenderMode drc = GX2GetSystemDRCMode();
    if (drc != GX2_DRC_RENDER_MODE_DISABLED) {
        GX2CalcDRCSize(drc, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8, GX2_BUFFERING_MODE_DOUBLE, &n, &unused);
        if (!(p = gpu_alloc_near(n, GX2_SCAN_BUFFER_ALIGNMENT))) return false;
        memset(p, 0, n);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU, p, n);
        GX2SetDRCBuffer(p, n, drc, GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8, GX2_BUFFERING_MODE_DOUBLE);
        GX2SetDRCScale(854, 480);
    }
    GX2SetSwapInterval(1);

    GX2Surface *s = &screen.surface;
    *s = (GX2Surface){ .dim = GX2_SURFACE_DIM_TEXTURE_2D, .width = 1280, .height = 720, .depth = 1, .mipLevels = 1, .format = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                       .use = (GX2SurfaceUse)(GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER), .tileMode = GX2_TILE_MODE_DEFAULT };
    GX2CalcSurfaceSizeAndAlignment(s);
    if (!(s->image = gpu_alloc_near(s->imageSize, s->alignment))) return false;
    memset(s->image, 0, s->imageSize);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, s->image, s->imageSize);
    screen.viewNumSlices = 1;
    GX2InitColorBufferRegs(&screen);
    screen_texture.surface = *s;
    screen_texture.viewNumSlices = 1; screen_texture.viewNumMips = 1;
    screen_texture.compMap = 0x00010203;
    GX2InitTextureRegs(&screen_texture);
    if (!shaders_init()) return false;
    gpu_state();
    // Does the graphics chip do what it is told? The log says so, before the game has drawn anything. (Cemu never writes the color where we can read it.)
    OSTime t = OSGetSystemTime();
    GX2ClearColor(&screen, 0.05f, 0.08f, 0.16f, 1);
    gpu_state();
    GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, screen.surface.image, screen.surface.imageSize);
    GX2Flush();
    BOOL ok = GX2DrawDone();
    unsigned us = (unsigned)OSTicksToMicroseconds(OSGetSystemTime() - t);
    DCInvalidateRange(screen.surface.image, 64);
    printf("draw: first test: %s after %u us, color %08x at %p, commands at %p, %s\n", ok ? "done" : "NOT DONE (Cemu always says so)", us, (unsigned)*(volatile uint32_t *)screen.surface.image,
           screen.surface.image, commands, GX2GetRetiredTimeStamp() >= GX2GetLastSubmittedTimeStamp() ? "all commands finished" : "COMMANDS LEFT");
    return true;
}

// ---- the work. The game's threads line it up and go on; the drawing thread does it in order, and the GPU comes after that. So three things run at
// the same time: the game on a frame, this thread and the GPU on the one before. What the game's memory has for the GPU must stay until the
// GPU is done, and the game knows when from its syncs (gpu_wait) and events (gpu_later), as on the Switch.

enum { EXECUTE = 1, PRESENT, GONE, TOUCHED, MOVIE, ROOM, NOTHING };
typedef struct { int what; uint32_t a, b; int32_t crop[4]; const uint8_t *picture; void *list; OSTime stamp, sent; } Job;
#define JOBS 256u
static Job jobs[JOBS];
static volatile uint32_t given, taken, finished;        // so many lined up, carried out here, done by the GPU
static volatile uint32_t shown_job[2];                  // the last two that showed a frame
static KThread *shows;                                  // the game's thread that does that
static OSMutex jobs_lock;
static OSCondition jobs_moved;
static OsWaiter *work;
static volatile int stop;                               // 1: please, 2: it has
static int overlap = -1;                                // ZLAU_OVERLAP=0: one after the other, as it was at first
static bool overlapping(void) { return overlap && !AB_OFF("overlap"); }

typedef struct { uint32_t job, address, value, add; } Later;
static Later later[1024];
static uint32_t later_from, later_to;                   // (only this thread)
void gpu_later(uint32_t address, uint32_t value, bool add) {    // a number for the game, once the GPU has done the work before it
    if (later_to - later_from == 1024) { GX2DrawDone(); jobs_look(); }
    if (later_to - later_from < 1024) later[later_to++ % 1024] = (Later){ taken + 1, address, value, add };
}
// Something in the same list is about to read this memory: numbers written to it before that in the list have to be there now
bool gpu_now(uint32_t from, uint32_t size) {
    bool any = false;
    for (uint32_t k = later_to; k != later_from && later[(k - 1) % 1024].job == taken + 1; k--) {
        Later *l = &later[(k - 1) % 1024];
        any |= l->address && l->address - from < size;
    }
    if (any) for (uint32_t k = later_from; k != later_to; k++) {        // (in the order they were written)
        Later *l = &later[k % 1024];
        if (l->job != taken + 1 || !l->address || l->address - from >= size) continue;
        g_st32(l->address, l->add ? g_ld32(l->address) + l->value : l->value);
        l->address = 0;
    }
    return any;
}
bool gpu_numbers(void) { return later_to != later_from && later[(later_to - 1) % 1024].job == taken + 1; }      // are there any?
static bool jobs_look(void) {                           // how far is the GPU? True: it has finished everything
    static OSTime last;
    uint32_t n = finished, all = taken;
    if (n != all) {
        OSTime retired = GX2GetRetiredTimeStamp();
        while (n != all && jobs[n % JOBS].stamp <= retired) {
            OSTime now = OSGetSystemTime(), from = jobs[n % JOBS].sent > last ? jobs[n % JOBS].sent : last;
            uint32_t ms = (uint32_t)OSTicksToMilliseconds(now - from);
            static int told;
            if (ms > 700 && jobs[n % JOBS].what == EXECUTE && gpu_frame > 1010) {
                if (told++ < 30) printf("draw: around frame %u: the graphics chip took %u ms\n", (unsigned)gpu_frame - 1000, (unsigned)ms);
                gpu_jammed();
            }
            last = now;
            n++;
        }
        if (n != finished) {
            while (later_from != later_to && (int32_t)(n - later[later_from % 1024].job) >= 0) {
                const Later *l = &later[later_from++ % 1024];
                if (l->address) g_st32(l->address, l->add ? g_ld32(l->address) + l->value : l->value);
            }
            OSLockMutex(&jobs_lock);
            finished = n;
            OSSignalCond(&jobs_moved);
            OSUnlockMutex(&jobs_lock);
        }
    }
    return n == all;
}
static void wait_for(volatile uint32_t *count, uint32_t job) {  // until so many are carried out (taken) or done (finished)
    if ((int32_t)(*count - job) >= 0) return;
    KThread *t = kthread_current();
    uint64_t from = os_now_ns();
    OSLockMutex(&jobs_lock);
    while ((int32_t)(*count - job) < 0 && stop != 2) OSWaitCond(&jobs_moved, &jobs_lock);
    OSUnlockMutex(&jobs_lock);
    if (t) t->waited_ns += os_now_ns() - from;
    timing_waited(count == &taken ? "drawing thread" : "graphics chip", 0, from);
}
static uint32_t line_up(Job j) {
    gpu_begin();
    OSLockMutex(&jobs_lock);
    while (given - finished >= JOBS && stop != 2) OSWaitCond(&jobs_moved, &jobs_lock);
    uint32_t n = given;
    jobs[n % JOBS] = j;
    given = n + 1;
    if (j.what == PRESENT) { shown_job[1] = shown_job[0]; shown_job[0] = n + 1; }
    OSUnlockMutex(&jobs_lock);
    os_wake(work);
    return n + 1;
}
uint32_t gpu_lined_up(void) { return given; }
void gpu_wait_job(uint32_t job) { if (work) wait_for(&finished, job); }
void gpu_finish(void) { gpu_wait_job(given); }
bool gpu_done(uint32_t job) { return !work || (int32_t)(finished - job) >= 0; }
// The game waits for a sync: for the work before it. The thread that shows the frames waits only for the frame before the one it showed last: it has
// two sets of what changes from frame to frame, and takes the older one next (found by ZLAA). Loading threads throw away what they waited for: all of it.
void gpu_wait(uint32_t job) {
    if (!work) return;
    if (kthread_current() == shows && overlapping() && (int32_t)(job - shown_job[1]) > 0) job = shown_job[1];
    wait_for(&finished, job);
}

// ---- showing

static void to_screen(void) {                           // what is in `screen`, to the TV and the GamePad
    static uint32_t n, never;
    uint32_t swaps = 0, flips = 0;
    GX2Flush();                                         // (the GPU starts on this one while the one before goes on the TV)
    OSTime t = OSGetSystemTime();
    for (;;) {                                          // the one before has to be on the TV: then the GPU is done with it, too
        OSTime a, b;
        GX2GetSwapStatus(&swaps, &flips, &a, &b);
        if (flips >= swaps) break;
        if (OSGetSystemTime() - t > (OSTime)OSSecondsToTicks(2)) { never++; break; }
        GX2WaitForVsync();
        jobs_look();
    }
    if (n <= 4 || n % 600 == 0) printf("draw: picture %u: %u swaps, %u of them on the TV, %u times waited in vain\n", (unsigned)n, (unsigned)swaps, (unsigned)flips, (unsigned)never);
    GX2CopyColorBufferToScanBuffer(&screen, GX2_SCAN_TARGET_TV);
    GX2CopyColorBufferToScanBuffer(&screen, GX2_SCAN_TARGET_DRC);
    GX2SwapScanBuffers();
    gpu_state();
    GX2Flush();
    if (!n++) { GX2DrawDone(); GX2SetTVEnable(TRUE); GX2SetDRCEnable(TRUE); }
}

// ZLAU_SHOTS=n or n,first,last: every n-th picture goes to the SD card, so that nobody has to take photos of the TV to compare it
#define BAR 90000u                                      // the number of the loading picture: the game never gets there with ZLAU_SHOTS
static void shot(uint32_t number) {
    static int every = -1, first, last = BAR - 1;
    if (every < 0 && (!getenv("ZLAU_SHOTS") || !getenv("ZLAU_RESULT") || sscanf(getenv("ZLAU_SHOTS"), "%d,%d,%d", &every, &first, &last) < 1)) every = 0;
    if (every <= 0 || (number < BAR ? number % (uint32_t)every || (int)number < first || (int)number > last : holding())) return;
    static const float whole[4] = { 0, 0, 1, 1 };
    char name[160];
    snprintf(name, sizeof name, "%s_%05u.bmp", getenv("ZLAU_RESULT"), (unsigned)number);
    gpu_save(&screen_texture, whole, name);
}
void gpu_save(const GX2Texture *t, const float part[4], const char *name) {     // a picture as a file, always 1280x720 (without smoothing)
    static const float all[4] = { 0, 0, 1280, 720 };
    GX2ColorBuffer b = { .viewNumSlices = 1 };
    b.surface = (GX2Surface){ .dim = GX2_SURFACE_DIM_TEXTURE_2D, .width = 1280, .height = 720, .depth = 1, .mipLevels = 1, .format = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                              .use = (GX2SurfaceUse)(GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER), .tileMode = GX2_TILE_MODE_LINEAR_ALIGNED };
    GX2CalcSurfaceSizeAndAlignment(&b.surface);
    uint8_t *m = b.surface.image = gpu_alloc(b.surface.imageSize, b.surface.alignment);
    if (!m) { printf("shot: no memory\n"); return; }
    GX2InitColorBufferRegs(&b);
    DCInvalidateRange(m, b.surface.imageSize);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, m, b.surface.imageSize);
    GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, t->surface.image, t->surface.imageSize);
    GX2SetColorBuffer(&b, GX2_RENDER_TARGET_0);
    draw_picture(&shader_show, t, part, all, false);
    GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, m, b.surface.imageSize);
    gpu_state();
    GX2DrawDone();
    DCInvalidateRange(m, b.surface.imageSize);
    const size_t size = 54 + 1280 * 720 * 3;
    uint8_t *file = holding() ? malloc(size) : m, *to = holding() && file ? file + 54 : m, head[54] = { 'B', 'M', [10] = 54, [14] = 40, [18] = 0x00, 0x05, [22] = 0x30, 0xFD, 0xFF, 0xFF, [26] = 1, [28] = 24 };     // 1280 x -720: from the top
    for (uint32_t y = 0; y < 720; y++) {
        const uint8_t *from = m + y * b.surface.pitch * 4;
        for (uint32_t x = 0; x < 1280; x++, from += 4, to += 3) { uint8_t red = from[0], blue = from[2]; to[1] = from[1]; to[0] = blue; to[2] = red; }
    }
    if (holding()) {
        if (file) memcpy(file, head, 54);
        hold_file(name, file, size);
        gpu_free(m);
        return;
    }
    int fd = open(name, O_CREAT | O_TRUNC | O_WRONLY, 0666);
    bool ok = fd >= 0 && write(fd, head, 54) == 54 && write(fd, m, 1280 * 720 * 3) == 1280 * 720 * 3;
    if (fd >= 0) close(fd);
    if (!ok) printf("shot: %s NOT saved\n", name);
    gpu_free(m);
}

// Until the game draws: how far it is, what it does, and for how long, so that slow and stuck look different. (The system's own text can't be used: it takes
// the graphics chip away from us.) The processor paints it, a few times a second, and the chip only puts it on the screen.
#include "letters.inc"
#define PANEL_W 800u
#define PANEL_H 144u
static GX2Texture panel;
static void paint(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    for (uint32_t *p = (uint32_t *)panel.surface.image + y * panel.surface.pitch; h--; p += panel.surface.pitch) for (uint32_t i = 0; i < w; i++) p[x + i] = color;
}
static uint32_t text_wide(const char *s) {
    uint32_t w = 0;
    for (; *s; s++) if (*s >= ' ' && *s <= '~') w += letter_wide[*s - ' '] - 2u;
    return w;
}
static void text(uint32_t x, uint32_t y, uint32_t light, const char *s) {       // light: 0 to 255
    static const uint32_t back[3] = { 13, 20, 41 };
    for (; *s; s++) {
        if (*s < ' ' || *s > '~') continue;
        uint32_t c = (uint32_t)(*s - ' '), w = letter_wide[c];
        if (x + w > PANEL_W) return;
        for (uint32_t j = 0; j < LETTER_HIGH; j++) {
            uint32_t *p = (uint32_t *)panel.surface.image + (y + j) * panel.surface.pitch + x;
            for (uint32_t i = 0; i < w; i++) {
                uint32_t k = j * w + i, v = letter_data[letter_at[c] + k / 2] >> (k & 1 ? 0 : 4) & 15;
                if (v) p[i] = (back[0] + (light - back[0]) * v / 15) << 24 | (back[1] + (light - back[1]) * v / 15) << 16 | (back[2] + (light - back[2]) * v / 15) << 8 | 255;
            }
        }
        x += w - 2;
    }
}
static void panel_show(const char *title, int percent, const char *line) {
    static OSTime start;
    static const char *shown;
    static const float whole[4] = { 0, 0, 1, 1 }, box[4] = { (1280 - PANEL_W) / 2, (720 - PANEL_H) / 2, PANEL_W, PANEL_H };
    if (shown != title) { shown = title; start = OSGetSystemTime(); }
    if (!panel.surface.image) {
        panel.surface = (GX2Surface){ .dim = GX2_SURFACE_DIM_TEXTURE_2D, .width = PANEL_W, .height = PANEL_H, .depth = 1, .mipLevels = 1, .format = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8,
                                      .use = GX2_SURFACE_USE_TEXTURE, .tileMode = GX2_TILE_MODE_LINEAR_ALIGNED };
        GX2CalcSurfaceSizeAndAlignment(&panel.surface);
        panel.surface.image = gpu_alloc(panel.surface.imageSize, panel.surface.alignment);
        if (!panel.surface.image) return;
        panel.viewNumSlices = 1; panel.viewNumMips = 1;
        panel.compMap = 0x00010203;
        GX2InitTextureRegs(&panel);
    }
    if (!panel.surface.image) return;
    GX2DrawDone();                                      // (it doesn't read the last one any more)
    char s[96];
    paint(0, 0, PANEL_W, PANEL_H, 0x0D1429FF);
    text(0, 0, 235, title);
    if (percent >= 0) {
        snprintf(s, sizeof s, "%d%%", percent);
        text(PANEL_W - 2 - text_wide(s), 0, 235, s);
        paint(0, 46, PANEL_W, 16, 0x2A3558FF);
        paint(0, 46, PANEL_W * (uint32_t)percent / 100, 16, 0xD0D0D0FF);
    }
    text(0, 74, 200, line);
    snprintf(s, sizeof s, "%u s", (unsigned)OSTicksToSeconds(OSGetSystemTime() - start));
    text(0, 108, 130, s);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, panel.surface.image, panel.surface.imageSize);
    GX2ClearColor(&screen, 13 / 255.0f, 20 / 255.0f, 41 / 255.0f, 1);
    gpu_state();
    GX2SetColorBuffer(&screen, GX2_RENDER_TARGET_0);
    draw_picture(&shader_show, &panel, whole, box, false);
    GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, screen.surface.image, screen.surface.imageSize);
    to_screen();
}
static void loading(void) {
    char line[96];
    uint32_t percent = (uint32_t)loading_percent();
    loading_text(line, sizeof line);
    panel_show("Loading", (int)percent, line);
    // ZLAU_SHOTS: three of them are kept, for 0, 35 and 70%
    static uint32_t kept;
    if (kept < 3 && percent >= kept * 35) { shot(BAR + kept); kept++; }
}
static void loading_over(void) {
    if (!panel.surface.image) return;
    GX2DrawDone();
    gpu_free(panel.surface.image);
    panel.surface.image = NULL;
}

static void present(const int32_t *crop, uint32_t texture) {
    draw_frame_end();
    static const TextureView whole;
    float upside_down[4] = { 0, 1, 1, 0 };             // the game's first row is the lowest
    static uint32_t shown;
    Image *h = image_find(texture, true);
    // The game's last step is a copy of the finished picture into the window's, in the screen's kind of numbers. Then we would copy that onto the screen: once is enough.
    // ZLAU_STRAIGHT=0: both. 2: every 100 pictures it is done both ways, and the log says how many pixels differ
    static int straight = -1;
    if (straight < 0) straight = getenv("ZLAU_STRAIGHT") ? atoi(getenv("ZLAU_STRAIGHT")) : getenv("ZLAU_SHOW") ? 0 : 1;
    const GX2Texture *from = NULL;
    uint8_t *once = NULL;
    if (h) {
        h->shown = true;
        int32_t c[4] = { 0, 0, 1280, 720 };
        if (crop[2] > 0 && crop[3] > 0) memcpy(c, crop, 16);
        if (straight && c[2] == 1280 && c[3] == 720 && ((uint32_t)h->surface.format & ~0x400u) == 0x1A) from = copy_shown(h, c);
    }
    if (from) {
        static GX2ColorBuffer coded;
        coded = screen;
        coded.surface.format = h->surface.format;
        GX2InitColorBufferRegs(&coded);
        image_flush();
        GX2SetColorBuffer(&coded, GX2_RENDER_TARGET_0);
        draw_picture(&shader_show, from, (float[4]){ 0, 1, 1, 0 }, (float[4]){ 0, 0, 1280, 720 }, false);
        GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, screen.surface.image, screen.surface.imageSize);
        if (straight == 2 && gpu_console && shown % 100 == 50 && (once = malloc(screen.surface.imageSize))) {
            GX2DrawDone();
            DCInvalidateRange(screen.surface.image, screen.surface.imageSize);
            memcpy(once, screen.surface.image, screen.surface.imageSize);
            from = NULL;
        }
    }
    if (h && !from) { copy_wanted(h); image_check(h); }
    const GX2Texture *t = from ? NULL : h ? image_texture(h, &((const Texture *)gptr(texture))->d, &whole, true) : NULL;      // (its numbers as they are: they are already what a screen wants)
    if (h) {                                            // the part of it that is to be seen: the window's crop, or as much as the screen has (handheld)
        int32_t c[4] = { 0, 0, 1280, 720 }, tw = (int32_t)h->desc.width, th = (int32_t)h->desc.height;
        if (crop[2] > 0 && crop[3] > 0) memcpy(c, crop, 16);
        if (c[0] >= 0 && c[1] >= 0 && c[0] + c[2] <= tw && c[1] + c[3] <= th) {
            upside_down[0] = (float)c[0] / (float)tw; upside_down[2] = (float)(c[0] + c[2]) / (float)tw;
            upside_down[3] = (float)c[1] / (float)th; upside_down[1] = (float)(c[1] + c[3]) / (float)th;
        }
    }
    image_flush();
    if (t) {
        static const float all[4] = { 0, 0, 1280, 720 };
        GX2SetColorBuffer(&screen, GX2_RENDER_TARGET_0);
        static int test = -1;                           // ZLAU_SHOW=1: everything the GPU draws into, side by side on blue
        if (test < 0) test = getenv("ZLAU_SHOW") ? atoi(getenv("ZLAU_SHOW")) : 0;
        if (test) {
            GX2ClearColor(&screen, 0.1f, 0.2f, 0.6f, 1);
            gpu_state();
            GX2SetColorBuffer(&screen, GX2_RENDER_TARGET_0);
            float box[4] = { 0, 0, 480, 270 };
            draw_picture(&shader_show, t, upside_down, box, true);
            memcpy(upside_down, (float[4]){ 0, 1, 1, 0 }, 16);
            for (uint32_t i = 0; i < 36 && (h = image_number(i)); i++) {
                TextureView v = { .set = VIEW_LEVELS, .num_levels = 1 };
                float at[4] = { (float)(i % 8 * 160), (float)(270 + i / 8 * 90), 156, 86 };
                if ((t = image_texture(h, &h->desc, &v, true))) draw_picture(&shader_show, t, upside_down, at, true);
                if (shown % 100 == 20) printf("show: %u: %ux%u format %#x, at %#x, drawn %u frames ago\n", (unsigned)i, (unsigned)h->desc.width, (unsigned)h->desc.height, (unsigned)h->desc.format, (unsigned)h->address, (unsigned)(gpu_frame - h->wrote_frame));
            }
        } else
        draw_picture(&shader_show, t, upside_down, all, true);
        GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, screen.surface.image, screen.surface.imageSize);
    }
    if (once) {
        uint32_t n = 0;
        GX2DrawDone();
        DCInvalidateRange(screen.surface.image, screen.surface.imageSize);
        for (uint32_t i = 0; i < screen.surface.imageSize / 4; i++) n += ((const uint32_t *)once)[i] != ((const uint32_t *)screen.surface.image)[i];
        printf("show: picture %u straight and by way of the window: %u pixels differ\n", (unsigned)gpu_frame - 1000, (unsigned)n);
        free(once);
    }
    dark_picture(&screen_texture, shown);
    shot(shown);                                        // (before the counter: these are for comparing)
    GX2SetColorBuffer(&screen, GX2_RENDER_TARGET_0);
    counter_draw();
    GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, screen.surface.image, screen.surface.imageSize);
    to_screen();
    loads_frame();
    shown++;
    gpu_frame++;
    images_place();
    temp_used = 0;
    data_frame();
    gpu_time(T_PRESENT);
    if (shown % 100 == 0) { printf("draw: the registers were shared out anew %u times in 100 pictures\n", (unsigned)gpu_shares); gpu_shares = 0; images_report(); shaders_report(); times_report(100); }
}

// ---- movies: the decoder's picture (all rows of brightness, then rows of color at half the size) drawn into the game's texture

static void movie(uint32_t texture, const uint8_t *picture, uint32_t size) {
    uint32_t w = size >> 16, h = size & 0xFFFF, row = UP(w, 256), rows = UP(h, 16);
    Image *to = texture ? image_find(texture, true) : NULL;
    static const TextureView whole = { .set = VIEW_LEVELS, .num_levels = 1 };
    GX2ColorBuffer b;
    if (!to) return;
    copy_rewrites(to, true);
    if (!image_color(to, &whole, &b)) return;
    b.surface.format = (GX2SurfaceFormat)((uint32_t)b.surface.format & ~0x400u);        // (the numbers as they are, no sRGB)
    GX2InitColorBufferRegs(&b);
    static GX2Texture t[2];
    for (int i = 0; i < 2; i++) {
        memset(&t[i], 0, sizeof t[i]);
        t[i].surface = (GX2Surface){ .dim = GX2_SURFACE_DIM_TEXTURE_2D, .width = w >> i, .height = h >> i, .depth = 1, .mipLevels = 1, .use = GX2_SURFACE_USE_TEXTURE,
                                     .format = i ? GX2_SURFACE_FORMAT_UNORM_R8_G8 : GX2_SURFACE_FORMAT_UNORM_R8, .tileMode = GX2_TILE_MODE_LINEAR_ALIGNED };
        GX2CalcSurfaceSizeAndAlignment(&t[i].surface);
        if (t[i].surface.pitch << i != row) gpu_warn("row length of a movie", t[i].surface.pitch);
        t[i].surface.image = (void *)(picture + (i ? row * rows : 0));
        t[i].viewNumMips = t[i].viewNumSlices = 1;
        t[i].compMap = SEL_MASK(0, 1, 4, 5);
        GX2InitTextureRegs(&t[i]);
    }
    static const SamplerDesc smooth = { .min_filter = 1, .mag_filter = 1 };
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, (void *)picture, row * rows * 3 / 2);
    GX2SetColorBuffer(&b, GX2_RENDER_TARGET_0);
    GX2SetPixelTexture(&t[1], 1);
    GX2SetPixelSampler(sampler_find(&smooth), 1);
    draw_picture(&shader_movie, &t[0], (float[4]){ 0, 0, 1, 1 }, (float[4]){ 0, 0, (float)to->shape.width, (float)to->shape.height }, true);
    image_written(to);
    image_flush();
}

// ---- the thread

static volatile bool ending;
void gpu_ending(void) { ending = true; if (work) os_wake(work); }

static void *thread(void *arg) {
    (void)arg;
    ready = start();
    failed = !ready;
    if (failed) fprintf(stderr, "draw: it can't start\n");
    if (ready && getenv("ZLAU_TEST_UNPACK")) unpack_test();
    OSLockMutex(&jobs_lock);
    begun = true;
    OSSignalCond(&jobs_moved);
    OSUnlockMutex(&jobs_lock);
    for (;;) {
        static bool shows_itself;                       // the game has shown its first frame. Until then: the bar, also between the first things it draws
        static OSTime bar;
        while (taken == given && !stop) {               // nothing to do: the bar while the game loads, or see how far the GPU is
            bool done = failed || jobs_look();
            os_wait(work, !done ? 500000 : (shows_itself && !ending) || !ready ? -1 : 250000000);
            if (ending && shows_itself && ready && !stop && taken == given && jobs_look() && OSGetSystemTime() - bar >= (OSTime)OSMillisecondsToTicks(240)) { panel_show("Saving", -1, saver_step); bar = OSGetSystemTime(); }
            if (!shows_itself && ready && !stop && taken == given && OSGetSystemTime() - bar >= (OSTime)OSMillisecondsToTicks(240)) { loading(); bar = OSGetSystemTime(); }
        }
        if (stop) {
            if (ready) { GX2DrawDone(); GX2SetTVEnable(FALSE); GX2SetDRCEnable(FALSE); GX2Shutdown(); }
            OSLockMutex(&jobs_lock);
            stop = 2;                                   // (whoever still has something to draw is let go)
            OSSignalCond(&jobs_moved);
            OSUnlockMutex(&jobs_lock);
            return NULL;
        }
        Job *j = &jobs[taken % JOBS];
        if (j->what == PRESENT && !shows_itself) { shows_itself = true; loading_over(); }
        gpu_changed();
        gpu_time(T_OTHER);
        if (!failed) switch (j->what) {
        case EXECUTE: nvn_run_list(j->list); gpu_time(T_DRAW); break;
        case PRESENT: present(j->crop, j->a); break;
        case GONE: images_gone(j->a, j->b); break;
        case TOUCHED: images_touched(j->a); break;
        case ROOM: images_room(j->a); break;
        case MOVIE: test_slow(2); movie(j->a, j->picture, j->b); break;
        } else if (j->what == EXECUTE) nvn_run_list(j->list);
        if (!failed) {
            GX2Flush();
            j->sent = OSGetSystemTime();
            j->stamp = GX2GetLastSubmittedTimeStamp();
            if (!overlapping() && (j->what == EXECUTE || j->what == MOVIE)) { GX2DrawDone(); gpu_time(T_WAIT); }
        }
        OSLockMutex(&jobs_lock);
        taken++;
        OSSignalCond(&jobs_moved);
        OSUnlockMutex(&jobs_lock);
        jobs_look();
    }
    return NULL;
}
void gpu_begin(void) {                                  // (or with the first thing to draw)
    if (begun) return;
    static OsMutex once = OS_MUTEX_INIT;
    os_lock(&once);
    if (!work) {
        overlap = !getenv("ZLAU_OVERLAP") || atoi(getenv("ZLAU_OVERLAP"));
        OSInitMutex(&jobs_lock);
        OSInitCond(&jobs_moved);
        work = os_waiter_new();
        // Its place among the game's threads on that core (the Switch's numbers, a lower one goes first). ZLAU_DRAW_PRIORITY
        os_thread_start(thread, NULL, 256 << 10, getenv("ZLAU_DRAW_PRIORITY") ? atoi(getenv("ZLAU_DRAW_PRIORITY")) : 46, 1, "drawing");
        OSLockMutex(&jobs_lock);
        while (!begun) OSWaitCond(&jobs_moved, &jobs_lock);
        OSUnlockMutex(&jobs_lock);
    }
    os_unlock(&once);
}
// For watch_wiiu.c: how far everything is
void gpu_state_text(char *s, size_t size) {
    OSTime sent = GX2GetLastSubmittedTimeStamp(), done = GX2GetRetiredTimeStamp();
    snprintf(s, size, "drawing: %u lists given, %u taken, %u done; the chip has %s", (unsigned)given, (unsigned)taken, (unsigned)finished,
             done >= sent ? "nothing left to do" : "WORK IT HASN'T FINISHED");
}
// The end of all drawing, before the program gives the screen back. Doesn't wait for ever: the graphics chip may hang.
bool gpu_stop(void) {
    if (!work) return true;
    stop = 1;
    os_wake(work);
    for (int i = 0; i < 60 && stop != 2; i++) OSSleepTicks(OSMillisecondsToTicks(50));
    return stop == 2;
}
uint32_t gpu_execute(void *list) {
    uint32_t job = line_up((Job){ .what = EXECUTE, .list = list });
    if (!overlapping()) wait_for(&finished, job);
    return job;
}
void gpu_present(const Window *w, uint32_t texture) {
    Job j = { .what = PRESENT, .a = texture };
    memcpy(j.crop, w->crop, sizeof j.crop);
    shows = kthread_current();
    uint32_t job = line_up(j);
    wait_for(&taken, overlapping() ? shown_job[1] : job);     // (not more than one frame waiting here)
}
void gpu_pool_gone(uint32_t from, uint32_t size) { if (work) wait_for(&finished, line_up((Job){ .what = GONE, .a = from, .b = size })); }
void gpu_make_room(uint32_t size) { if (work) wait_for(&finished, line_up((Job){ .what = ROOM, .a = size })); }
void gpu_texels_written(uint32_t texture) { if (work) wait_for(&taken, line_up((Job){ .what = TOUCHED, .a = texture })); }
uint32_t gpu_movie(uint32_t texture, const uint8_t *nv12, uint32_t w, uint32_t h) {
    return work ? line_up((Job){ .what = MOVIE, .a = texture, .b = w << 16 | h, .picture = nv12 }) : 0;
}
