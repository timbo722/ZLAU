// The pictures of the game's movies, by the Wii U's own H.264 decoder. The files are made from the player's copy by tools/m6/movies.py
// and lie on the SD card. The game goes on reading its own movie (movie.c), which gives the sound and the time of every picture.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#ifdef __WIIU__
#include "movie_wiiu.h"
#include "nvn/commands.h"
#include "nvn/gpu_wiiu.h"
#include "os.h"
#include <coreinit/cache.h>
#include <coreinit/condition.h>
#include <coreinit/mutex.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <malloc.h>
#include <h264/decode.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint32_t offset, size, ms, start; } Picture;   // start: decoding can begin there
#define AHEAD 3                                                 // pictures decoded before the game asks for them
#define NFRAMES (8 + AHEAD)                                     // more than movie.c keeps, so one that is shown isn't written over
struct Movie {
    FILE *f;
    uint32_t width, height, n, next, frame_size;
    Picture *p;
    uint8_t *in, *frame[NFRAMES];
    uint32_t in_size;
    uint32_t shown[NFRAMES];                                    // the last job that shows it
    void *block, *decoder;                                      // block: all the memory in one
    uint32_t decoder_size, broken, restarts;
    int frame_next, out;                                        // out: what the decoder gave back last
    bool open;
    uint32_t count, late;
    OSTime reading, decoding, longest, longest_wait;
    uint32_t longest_at;
    // The helper: decodes the next pictures while the game's thread, which also has to fetch the sound, goes on. Under the lock: all of this.
    OSMutex lock;
    OSCondition moved;
    OSThread thread;
    uint8_t *stack;
    struct { uint32_t i; int out; bool ok; } ready[AHEAD];
    uint32_t n_ready, ahead;                                    // ahead: how many it may have ready; 0: no helper
    bool busy, quit;
    OSTime waited, longest_ask;
    uint32_t asked;
};

static uint32_t adler32(const uint8_t *p, uint32_t n) {
    uint32_t a = 1, b = 0;
    for (uint32_t i = 0; i < n; i++) { a = (a + p[i]) % 65521; b = (b + a) % 65521; }
    return b << 16 | a;
}
static Movie *playing[4];                                      // the callback says nothing about whose picture it is but where it lies
static void output(H264DecodeOutput *o) {
    for (int i = 0; i < o->frameCount; i++) {
        H264DecodeResult *r = o->decodeResults[i];
        for (int j = 0; j < 4; j++) for (int k = 0; playing[j] && k < NFRAMES; k++) if (playing[j]->frame[k] == r->framebuffer) playing[j]->out = k;
        static bool told;
        if (!told) { told = true; printf("movie: the decoder gives %dx%d, rows of %d\n", (int)r->width, (int)r->height, (int)r->nextLine); }
    }
}
static bool say(const char *what, int error) { if (error) fprintf(stderr, "movie: %s: error %#x\n", what, (unsigned)error); return !error; }

static bool begin(Movie *m) {
    return m->open = say("decoder", H264DECInitParam((int32_t)m->decoder_size, m->decoder)) && say("where pictures go", H264DECSetParam_FPTR_OUTPUT(m->decoder, output))
           && say("one at a time", H264DECSetParam_OUTPUT_PER_FRAME(m->decoder, 1))
           && say("open", H264DECOpen(m->decoder)) && say("begin", H264DECBegin(m->decoder));
}
static void end(Movie *m) {
    if (m->open) { H264DECFlush(m->decoder); H264DECEnd(m->decoder); H264DECClose(m->decoder); }
    m->open = false;
}
// The decoder chip most likely reaches only one stretch of 256 MiB at a time: on the console a movie broke off at the first picture that lay in another
// one than the rest. So all of a movie's memory is one block that no such border goes through. It is kept for the next movie (once the game has
// been in its menus or a level, there is hardly such a piece left), until the pictures of the game need it: 36 MiB. Then the next movie, back on
// the title screen or at the end, has pictures given up for it.
static struct { void *p; uint32_t size; volatile uint32_t used; } kept;
bool movie_lends(void) {
    if (os_swap(&kept.used, 1)) return false;                   // (a movie plays)
    void *p = kept.p;
    kept.p = NULL;
    if (p) { gpu_free(p); printf("movie: its %u KiB go to the game's pictures\n", (unsigned)(kept.size >> 10)); }
    os_swap(&kept.used, 0);
    return p != NULL;
}
static bool memory(Movie *m) {
    if (!say("memory for the decoder", H264DECMemoryRequirement(100, 32, (int32_t)m->width, (int32_t)m->height, &m->decoder_size))) return false;    // high profile, level 3.2: what tools/m6/movies.py makes
    uint32_t a = UP(m->decoder_size, 0x1000), b = UP(m->in_size, 0x1000), c = UP(m->frame_size, 0x1000), all = a + b + c * NFRAMES;
    void *p[4] = { NULL };
    int n = 0;
    const uint32_t need = all;
    const bool mine = !os_swap(&kept.used, 1);
    if (mine && kept.p && kept.size >= all) { m->block = kept.p; goto have; }
    if (mine && kept.p) { gpu_free(kept.p); kept.p = NULL; }
    if (mine) all += 1 << 20;                                   // (some more, for a movie with larger pictures)
    if (!gpu_has_room(all)) gpu_make_room(all);
    while (n < 4 && (p[n] = gpu_alloc(all, 0x1000)) && (uint32_t)p[n] >> 28 != ((uint32_t)p[n] + all - 1) >> 28) n++;
    if (n < 4 && p[n]) m->block = p[n]; else if (n) { m->block = p[--n]; fprintf(stderr, "movie: only memory across a border\n"); }
    while (n--) gpu_free(p[n]);
    if (!m->block) { fprintf(stderr, "movie: no %u KiB\n", (unsigned)(all >> 10)); if (mine) os_swap(&kept.used, 0); return false; }
    if (mine) { kept.p = m->block; kept.size = all; }
    all = need;
have:
    m->decoder = m->block; m->in = (uint8_t *)m->block + a;
    for (int k = 0; k < NFRAMES; k++) m->frame[k] = (uint8_t *)m->block + a + b + c * (uint32_t)k;
    printf("movie: %ux%u, %u pictures, decoder %u KiB, pictures %u KiB, all at %p to %p\n", (unsigned)m->width, (unsigned)m->height, (unsigned)m->n, (unsigned)(m->decoder_size >> 10),
           (unsigned)(c * NFRAMES >> 10), m->block, (void *)((uint8_t *)m->block + all));
    for (int j = 0; j < 4; j++) if (!playing[j]) { playing[j] = m; break; }
    return true;
}

static bool one(Movie *m, uint32_t i);
static int helper(int argc, void *arg) {
    (void)argc;
    Movie *m = arg;
    OSLockMutex(&m->lock);
    while (!m->quit) {
        uint32_t i = m->n_ready ? m->ready[m->n_ready - 1].i + 1 : m->next;
        if (m->busy || m->n_ready >= m->ahead || i >= m->n || !m->count || m->broken) { OSWaitCond(&m->moved, &m->lock); continue; }
        m->busy = true;
        OSUnlockMutex(&m->lock);
        m->out = -1;
        bool ok = one(m, i);
        OSLockMutex(&m->lock);
        m->busy = false;
        m->ready[m->n_ready].i = i; m->ready[m->n_ready].out = m->out; m->ready[m->n_ready++].ok = ok;
        OSSignalCond(&m->moved);
    }
    OSUnlockMutex(&m->lock);
    return 0;
}
static void helper_start(Movie *m) {
    const char *s = getenv("ZLAU_MOVIE_AHEAD");                 // (0: as it was, the game's thread decodes)
    m->ahead = s ? (uint32_t)atoi(s) : AHEAD;
    if (m->ahead > AHEAD) m->ahead = AHEAD;
    OSInitMutex(&m->lock);
    OSInitCond(&m->moved);
    if (!m->ahead || !(m->stack = memalign(32, 64 << 10))) { m->ahead = 0; return; }
    // (above the game's threads: it mostly waits for the decoder chip)
    if (!OSCreateThread(&m->thread, helper, 1, m, m->stack + (64 << 10), 64 << 10, 7, OS_THREAD_ATTRIB_AFFINITY_CPU2)) { m->ahead = 0; return; }
    OSSetThreadName(&m->thread, "movie");
    OSResumeThread(&m->thread);
}

Movie *movie_open(const uint8_t *first, uint32_t size) {
    static const char *names[3] = { "title", "opening", "ending" };
    uint32_t mark = adler32(first, size);
    const char *folder = getenv("ZLAU_MOVIES") ? getenv("ZLAU_MOVIES") : "fs:/vol/external01/zlau/movies";
    for (int i = 0; i < 3; i++) {
        char path[256];
        uint32_t h[6];                                          // "ZLAUMOV1", width, height, pictures, the mark
        snprintf(path, sizeof path, "%s/%s.h264", folder, names[i]);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        if (fread(h, 4, 6, f) != 6 || memcmp(h, "ZLAUMOV1", 8) || h[5] != mark) { fclose(f); continue; }
        Movie *m = calloc(1, sizeof *m);
        if (!m) { fclose(f); return NULL; }
        m->f = f; m->width = h[2]; m->height = h[3]; m->n = h[4]; m->out = -1;
        m->frame_size = UP(m->width, 256) * UP(m->height, 16) * 3 / 2;
        m->p = malloc(m->n * sizeof *m->p);
        bool ok = m->p && fread(m->p, sizeof *m->p, m->n, f) == m->n;
        for (uint32_t k = 0; ok && k < m->n; k++) if (m->p[k].size > m->in_size) m->in_size = m->p[k].size;
        if (ok && memory(m) && begin(m)) { helper_start(m); printf("movie: %s, %u pictures ahead\n", names[i], (unsigned)m->ahead); return m; }
        fprintf(stderr, "movie: %s can't be played\n", names[i]);
        movie_close(m);
        return NULL;
    }
    fprintf(stderr, "movie: none of ours begins with %u bytes, %08x\n", (unsigned)size, (unsigned)mark);
    return NULL;
}

void movie_close(Movie *m) {
    if (!m) return;
    if (m->ahead) {
        OSLockMutex(&m->lock);
        m->quit = true;
        OSSignalCond(&m->moved);
        OSUnlockMutex(&m->lock);
        OSJoinThread(&m->thread, NULL);
    }
    free(m->stack);
    if (m->asked) printf("movie: the game waited %.1f ms for each picture, at most %.1f\n", (double)OSTicksToMicroseconds(m->waited) / 1000 / m->asked, (double)OSTicksToMicroseconds(m->longest_ask) / 1000);
    if (m->count) printf("movie: %u pictures, reading %.1f ms and decoding %.1f ms each, at most %.1f together (picture %u, %.1f of it waiting for the GPU); %u skipped to catch up\n", (unsigned)m->count, (double)OSTicksToMicroseconds(m->reading) / 1000 / m->count,
                         (double)OSTicksToMicroseconds(m->decoding) / 1000 / m->count, (double)OSTicksToMicroseconds(m->longest) / 1000,
                         (unsigned)m->longest_at, (double)OSTicksToMicroseconds(m->longest_wait) / 1000, (unsigned)m->late);
    end(m);
    for (int j = 0; j < 4; j++) if (playing[j] == m) playing[j] = NULL;
    gpu_finish();                                               // (the GPU may still be reading one of them)
    if (m->block && m->block == kept.p) os_swap(&kept.used, 0); else if (m->block) gpu_free(m->block);
    if (m->f) fclose(m->f);
    free(m->p);
    free(m);
}

static bool one(Movie *m, uint32_t i) {
    const Picture *p = &m->p[i];
    OSTime a = OSGetTime();
    if (fseek(m->f, (long)p->offset, SEEK_SET) || fread(m->in, 1, p->size, m->f) != p->size) { fprintf(stderr, "movie: picture %u can't be read\n", (unsigned)i); return false; }
    DCFlushRange(m->in, p->size);
    OSTime b = OSGetTime();
    uint8_t *to = m->frame[m->frame_next];
    gpu_wait_job(m->shown[m->frame_next]);
    OSTime w = OSGetTime();
    m->frame_next = (m->frame_next + 1) % NFRAMES;
    int error = H264DECSetBitstream(m->decoder, m->in, p->size, (double)p->ms);
    if (!error) error = H264DECExecute(m->decoder, to);
    test_slow(1);
    OSTime c = OSGetTime();
    m->reading += b - a; m->decoding += c - b; m->count++;
    if (c - a > m->longest) { m->longest = c - a; m->longest_at = i; m->longest_wait = w - b; }
    static int told, pretend = -1;                              // ZLAU_TEST_MOVIE=n: as if the decoder broke off at picture n
    if (pretend < 0) pretend = getenv("ZLAU_TEST_MOVIE") ? atoi(getenv("ZLAU_TEST_MOVIE")) : 0;
    if (pretend && (int)i == pretend && !m->restarts) error = 0x1060000;
    if (error & 0xFFFFFF00) { m->broken++; if (told < 5) { told++; fprintf(stderr, "movie: picture %u: %#x, %u bytes at %p to %p\n", (unsigned)i, (unsigned)error, (unsigned)p->size, (void *)m->in, (void *)to); } }
    return true;
}

static int now(Movie *m, int64_t ms);
int movie_decode(Movie *m, int64_t us) {
    int64_t ms = us / 1000;
    OSTime a = OSGetTime();
    OSLockMutex(&m->lock);
    while (m->busy && !m->n_ready) OSWaitCond(&m->moved, &m->lock);      // it is being decoded right now
    int out;
    if (m->n_ready && llabs((int64_t)m->p[m->ready[0].i].ms - ms) <= 8 && !m->broken) {
        out = m->ready[0].ok ? m->ready[0].out : -1;
        m->next = m->ready[0].i + 1;
        memmove(m->ready, m->ready + 1, --m->n_ready * sizeof m->ready[0]);
    } else {                                                    // the first, a jump, or the decoder has to start again: here and now
        while (m->busy) OSWaitCond(&m->moved, &m->lock);
        if (m->n_ready) m->next = m->ready[m->n_ready - 1].i + 1;        // (where the decoder is)
        m->n_ready = 0;
        out = now(m, ms);
    }
    OSSignalCond(&m->moved);
    OSUnlockMutex(&m->lock);
    a = OSGetTime() - a;
    m->waited += a; m->asked++;
    if (a > m->longest_ask) m->longest_ask = a;
    return out;
}
static int now(Movie *m, int64_t ms) {
    uint32_t i = m->next;
    if (m->broken && m->restarts < 20) {                        // it doesn't recover by itself: open it again, and go on from the last whole picture
        end(m);
        m->broken = 0; m->restarts++;
        printf("movie: the decoder starts again%s\n", begin(m) ? "" : ": it can't");
        if (!m->open) return -1;
        i = m->n; m->next = m->n;
    }
    if (i >= m->n || llabs((int64_t)m->p[i].ms - ms) > 8) {     // not the one after the last: from the start again, or a jump
        for (i = 0; i + 1 < m->n && (int64_t)m->p[i].ms + 8 < ms; i++) { }
        uint32_t k = i;
        while (k && !m->p[k].start) k--;
        if (m->next <= i && m->next > k) k = m->next;
        for (; k < i; k++, m->late++) if (!one(m, k)) return -1;
    }
    m->out = -1;
    if (!one(m, i)) return -1;
    m->next = i + 1;
    return m->out;
}

void movie_show(Movie *m, int picture, uint32_t texture) { if (picture >= 0) m->shown[picture] = gpu_movie(texture, m->frame[picture], m->width, m->height); }
#endif
