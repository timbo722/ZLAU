// The textures of a map before they are drawn. (Part of textures_wiiu.c.)
//
// The game sets up all textures of a map at its start; their pixels stay on the SD card until one is drawn, and then the picture has to wait for them. But the game
// opens a part of the map long before it comes into sight, and tools/m6/parts.py has written down which textures each part uses (zlau/parts.bin). So: when a part
// is opened its textures are queued; after each picture the drawing thread makes room for up to two of them, and a thread of its own reads the pixels and puts them in
// order. They are the same bytes in the same place as without it, only earlier. If one is needed while it is being loaded, the drawing thread waits for it.
// ZLAU_AHEAD=MiB that textures nobody has drawn yet may take (the standard is 20; 0: off)
//
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include <coreinit/condition.h>
#include <coreinit/mutex.h>
#include <coreinit/thread.h>
#include <stdlib.h>

typedef struct { char name[24]; uint32_t first, n; } Part;
typedef struct { uint32_t number, at, size; } Entry;
typedef struct { uint32_t number, at, texture, address; } Known;
static struct {
    int state;                                          // 0: not looked yet, 1: on, 2: off
    uint32_t limit, nparts, nknown;
    const Part *parts;
    const Entry *entries;
    Known *known;                                       // each texture once, in order, and where the game has it
    uint16_t queue[256]; uint8_t tries[256];            // parts the game has opened
    uint32_t in, out, at;                               // at: the entry of the part at `out` that comes next
    Image *job[2];
    uint32_t bytes;                                     // loaded and not drawn yet
    uint32_t loaded, loaded_bytes, hits, hit_bytes, waits, dropped, no_room, short_until, again_at;
    OSTime waited;
} ahead;
static OsMutex ahead_lock = OS_MUTEX_INIT;              // for the queue and `known` (the game's threads)
static OSMutex job_lock;
static OSCondition job_moved;
static OSThread ahead_thread;
enum { AHEAD_PRIORITY = 21, AHEAD_RESERVE = 12 << 20 };  // just behind the game's threads and the drawing thread; memory that stays free

static bool pixels(Image *h, OSTime *between);

static int known_order(const void *a, const void *b) {
    const Known *x = a, *y = b;
    return x->number != y->number ? (x->number < y->number ? -1 : 1) : x->at != y->at ? (x->at < y->at ? -1 : 1) : 0;
}
static Known *known_find(uint32_t number, uint32_t at) {
    Known k = { number, at, 0, 0 };
    return bsearch(&k, ahead.known, ahead.nknown, sizeof k, known_order);
}
static int ahead_helper(int argc, const char **argv) {
    (void)argc; (void)argv;
    OSLockMutex(&job_lock);
    for (;;) {
        Image *h = NULL;
        for (int k = 0; k < 2 && !h; k++) if (ahead.job[k] && ahead.job[k]->loading == 1) h = ahead.job[k];
        if (!h) { OSWaitCond(&job_moved, &job_lock); continue; }
        OSUnlockMutex(&job_lock);
        OSTime between;
        if (!pixels(h, &between)) h->failed = 1;        // (no memory: ahead_finish has it loaded again when it is drawn)
        DCFlushRange(h->surface.image, h->bytes);
        OSLockMutex(&job_lock);
        h->loading = 2;
        OSSignalCond(&job_moved);
    }
    return 0;
}
static bool ahead_on(void) {                            // (with ahead_lock)
    if (ahead.state) return ahead.state == 1;
    ahead.state = 2;
    ahead.limit = (getenv("ZLAU_AHEAD") ? (uint32_t)atoi(getenv("ZLAU_AHEAD")) : 20) << 20;
    if (!ahead.limit) return false;
    FILE *f = fopen("fs:/vol/external01/zlau/parts.bin", "rb");
    uint32_t head[4];                                   // "ZLAUPRT1", parts, entries
    if (!f || fread(head, 4, 4, f) != 4 || memcmp(head, "ZLAUPRT1", 8) || head[2] > 4096 || head[3] > 200000) { if (f) fclose(f); printf("ahead: no list of the map's parts\n"); return false; }
    uint32_t size = head[2] * sizeof(Part) + head[3] * sizeof(Entry);
    uint8_t *b = malloc(size), *stack = memalign(32, 64 << 10);
    Known *all = malloc(head[3] * sizeof *all);
    bool ok = b && stack && all && fread(b, 1, size, f) == size;
    fclose(f);
    if (!ok) { free(b); free(stack); free(all); printf("ahead: the list of the map's parts can't be read\n"); return false; }
    ahead.parts = (const Part *)b; ahead.nparts = head[2];
    ahead.entries = (const Entry *)(b + head[2] * sizeof(Part));
    for (uint32_t k = 0; k < head[3]; k++) all[k] = (Known){ ahead.entries[k].number, ahead.entries[k].at, 0, 0 };
    qsort(all, head[3], sizeof *all, known_order);
    for (uint32_t k = 0; k < head[3]; k++) if (!ahead.nknown || known_order(&all[ahead.nknown - 1], &all[k])) all[ahead.nknown++] = all[k];
    ahead.known = all;
    for (uint32_t k = 0; k < ahead.nparts; k++)         // files whose textures are all loaded at once: see early_frame
        if (ahead.parts[k].name[0] == '=' && nalways < 4) always[nalways++] = ahead.entries[ahead.parts[k].first].number;
    OSInitMutex(&job_lock);
    OSInitCond(&job_moved);
    if (!OSCreateThread(&ahead_thread, (OSThreadEntryPointFn)ahead_helper, 0, NULL, stack + (64 << 10), 64 << 10, AHEAD_PRIORITY, OS_THREAD_ATTRIB_AFFINITY_CPU0 | OS_THREAD_ATTRIB_AFFINITY_CPU2)) return false;
    OSSetThreadName(&ahead_thread, "textures ahead");
    OSResumeThread(&ahead_thread);
    printf("ahead: %u parts, %u textures, up to %u MiB\n", (unsigned)ahead.nparts, (unsigned)ahead.nknown, (unsigned)(ahead.limit >> 20));
    __atomic_store_n(&ahead.state, 1, __ATOMIC_RELEASE);
    return true;
}
void textures_part_opened(const char *path) {           // (on a thread of the game)
    if (__atomic_load_n(&ahead.state, __ATOMIC_ACQUIRE) == 2) return;
    const char *name = strrchr(path, '/'), *end = strrchr(path, '.');
    if (!name || !end || strcmp(end, ".bfres") || !strstr(path, "/map/") || end - ++name > 23) return;
    os_lock(&ahead_lock);
    if (ahead_on())
        for (uint32_t k = 0; k < ahead.nparts; k++)
            if (!strncmp(ahead.parts[k].name, name, (size_t)(end - name)) && !ahead.parts[k].name[end - name]) {
                if (ahead.in - ahead.out < 256) { ahead.queue[ahead.in % 256] = (uint16_t)k; ahead.tries[ahead.in++ % 256] = 0; }
                break;
            }
    os_unlock(&ahead_lock);
}
static void ahead_made(uint32_t texture, uint32_t address) {                        // (on a thread of the game)
    if (__atomic_load_n(&ahead.state, __ATOMIC_ACQUIRE) == 2 || !stand_in(address)) return;
    os_lock(&ahead_lock);
    Known *k = ahead_on() ? known_find(g_ld32(address + 8), g_ld32(address + 12)) : NULL;
    if (k) { k->texture = texture; k->address = address; }
    os_unlock(&ahead_lock);
}

// ---- from here on the drawing thread ----
static void ahead_finish(Image *h) {                    // the helper is done with it
    for (int k = 0; k < 2; k++) if (ahead.job[k] == h) ahead.job[k] = NULL;
    h->loading = 0;
    h->filled = !h->failed;
    h->checked = gpu_frame;
    h->changed = gpu_frame - 1000;
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, h->surface.image, h->bytes);
    ahead.loaded++; ahead.loaded_bytes += h->bytes;
}
static void ahead_wait(Image *h) {
    OSTime from = OSGetTime();
    OSLockMutex(&job_lock);
    if (h->loading == 1) {
        OSSetThreadPriority(&ahead_thread, 7);
        while (h->loading == 1) OSWaitCond(&job_moved, &job_lock);
        OSSetThreadPriority(&ahead_thread, AHEAD_PRIORITY);
        ahead.waits++;
    }
    ahead_finish(h);
    OSUnlockMutex(&job_lock);
    ahead.waited += OSGetTime() - from;
}
// ZLAU_AHEAD_CHECK=1: at its first use each one is loaded again as if it hadn't been, and compared byte by byte
static void ahead_check(Image *h) {
    static int on = -1;
    static uint32_t looked, wrong;
    if (on < 0) on = getenv("ZLAU_AHEAD_CHECK") && atoi(getenv("ZLAU_AHEAD_CHECK"));
    if (!on) return;
    void *mine = h->surface.image, *other = gpu_alloc(h->bytes, h->surface.alignment > 256 ? h->surface.alignment : 256);
    if (!other) { printf("ahead: no memory to check one\n"); return; }
    memset(other, 0, h->bytes);
    h->surface.image = other;
    OSTime between;
    bool ok = pixels(h, &between);
    h->surface.image = mine;
    uint32_t most = 0;
    for (uint32_t k = 0; k < h->bytes; k++) most |= ((uint8_t *)mine)[k];
    bool same_bytes = ok && !memcmp(mine, other, h->bytes);
    gpu_free(other);
    wrong += !same_bytes;
    if (++looked % 10 == 0 || !same_bytes) printf("ahead: checked %u, %u of them wrong; the last %u KiB, %s\n", (unsigned)looked, (unsigned)wrong, (unsigned)(h->bytes >> 10), most ? "not empty" : "EMPTY");
}
static void ahead_leaves(Image *h) { h->ahead = false; ahead.bytes -= h->bytes; }  // drawn for the first time, or given up
static bool ahead_drop(uint32_t quiet) {                // the oldest that nobody has drawn (so the graphics chip doesn't know it)
    Image **old = NULL;
    for (int b = 0; b < BUCKETS; b++)
        for (Image **p = &images[b]; *p; p = &(*p)->next)
            if ((*p)->ahead && !(*p)->loading && gpu_frame - (*p)->used_frame >= quiet && (!old || gpu_frame - (*p)->used_frame > gpu_frame - (*old)->used_frame)) old = p;
    if (!old) return false;
    destroy(old);
    ahead.dropped++;
    if (!quiet) ahead.again_at = gpu_frame + 120;       // (they gave way to something urgent: once more when that is over)
    return true;
}
static void ahead_frame(void) {                         // (after each picture)
    if (__atomic_load_n(&ahead.state, __ATOMIC_ACQUIRE) != 1) return;
    if (gpu_frame % 100 == 0 && (ahead.loaded || ahead.hits || ahead.in != ahead.out)) {
        printf("ahead: [%d] %u textures loaded, %u KiB; %u drawn for the first time, %u KiB; waited %u times, %u us; %u given up; %u KiB not drawn yet, %u parts to go; no room %u times\n", (int)gpu_frame - 1000,
               (unsigned)ahead.loaded, (unsigned)(ahead.loaded_bytes >> 10), (unsigned)ahead.hits, (unsigned)(ahead.hit_bytes >> 10), (unsigned)ahead.waits, (unsigned)OSTicksToMicroseconds(ahead.waited),
               (unsigned)ahead.dropped, (unsigned)(ahead.bytes >> 10), (unsigned)(ahead.in - ahead.out), (unsigned)ahead.no_room);
        ahead.loaded = ahead.loaded_bytes = ahead.hits = ahead.hit_bytes = ahead.waits = ahead.dropped = ahead.no_room = 0; ahead.waited = 0;
    }
    OSLockMutex(&job_lock);
    for (int k = 0; k < 2; k++) if (ahead.job[k] && ahead.job[k]->loading == 2) ahead_finish(ahead.job[k]);
    OSUnlockMutex(&job_lock);
    if ((int32_t)(gpu_frame - ahead.short_until) < 0) return;
    for (int looked = 0; looked < 64 && (!ahead.job[0] || !ahead.job[1]); looked++) {
        os_lock(&ahead_lock);
        if (ahead.out == ahead.in && ahead.again_at && (int32_t)(gpu_frame - ahead.again_at) >= 0) {
            ahead.out = ahead.in > 100 ? ahead.in - 100 : 0;                    // the last 100 parts again; what is there already is passed over
            ahead.at = ahead.again_at = 0;
        }
        bool any = ahead.out != ahead.in;
        const Part *part = any ? &ahead.parts[ahead.queue[ahead.out % 256]] : NULL;
        if (any && ahead.at >= part->n) { ahead.out++; ahead.at = 0; os_unlock(&ahead_lock); continue; }
        const Entry *e = any ? &ahead.entries[part->first + ahead.at] : NULL;
        Known k = { 0 };
        if (any) k = *known_find(e->number, e->at);
        if (any && !k.texture && ahead.tries[ahead.out % 256] < (ahead.at ? 60 : 250)) {           // the part was opened before its textures were set up: wait
            ahead.tries[ahead.out % 256]++;             // for them, in order, as the game opens the nearest parts first; but not for ever
            os_unlock(&ahead_lock);
            return;
        }
        os_unlock(&ahead_lock);
        if (!any) return;
        const Texture *t = k.texture ? gptr(k.texture) : NULL;
        bool good = t && (uint32_t)t->address == k.address && t->d.width && stand_in(k.address) && g_ld32(k.address + 8) == e->number && g_ld32(k.address + 12) == e->at;
        for (Image *h = good ? images[BUCKET(k.address)] : NULL; h; h = h->next) if (h->address == k.address && same(&h->desc, &t->d)) { good = false; break; }
        if (!good) { ahead.at++; continue; }
        while (ahead.bytes + e->size > ahead.limit) if (!ahead_drop(600)) { ahead.short_until = gpu_frame + 30; return; }
        if (!gpu_has_room(AHEAD_RESERVE + e->size) && !(movie_lends() && gpu_has_room(AHEAD_RESERVE + e->size))) { ahead.no_room++; ahead.short_until = gpu_frame + 60; return; }
        no_making_room = true;
        Image *h = create(t, false);
        no_making_room = false;
        if (!h) { ahead.short_until = gpu_frame + 60; return; }
        ahead.at++;
        h->used_frame = gpu_frame;
        h->hash = hash_of(h);
        h->ahead = true;
        ahead.bytes += h->bytes;
        OSLockMutex(&job_lock);
        h->loading = 1;
        ahead.job[ahead.job[0] ? 1 : 0] = h;
        OSSignalCond(&job_moved);
        OSUnlockMutex(&job_lock);
    }
}
