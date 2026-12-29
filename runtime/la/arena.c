// Where the game's big blocks of memory go.
//
// The game takes one block of memory (the heap) for everything (3,284 MiB) and divides it with nn::mem::StandardAllocator objects, most of
// them made inside blocks of the first. A Wii U has a quarter of that, and no way to give memory to a page when it is
// first used. So the allocator's functions are replaced here:
//   - An allocator the game makes in a big block is given a smaller place of its own (makes[], real memory).
//   - The big blocks themselves, and those only the GPU would use, get addresses where there is no memory (takes[]).
// The sizes are what Mabe Village used in the PC build with some room to spare. Too little: the game's own allocator
// runs out, or a block marked "part" is written past its real part (ZLAU_GUARD=1 on the PC catches that,
// ZLAU_GUARD=2 allows it, to see with ZLAU_TRACE_MEM=1 what is used).
// ZLAU_TRACE_MEM=1: name every block of 1 MiB and more, and every allocator.
// ZLAU_HEAPS=1: every 10 seconds, how much of each allocator is in use, and the most there was (looked at after every block of 16 KiB and more).
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "arena.h"
#include "guest_memory.h"
#include "hle.h"
#include <stdio.h>
#include <stdlib.h>

#define SA "_ZN2nn3mem17StandardAllocator"
#define MIB(x) ((uint32_t)((x) * 1048576.0))
#define REST 0xFFFFFFFFu                            // all that is left
static struct { uint32_t asks, gets, at; } makes[] = {   // Initialize(address, size)
    { MIB(3284), MIB(56), 0 },                         // everything not listed (always at the start of the heap)
    { MIB(64), MIB(1), 0 }, { MIB(8), MIB(1), 0 },
    { MIB(749.5), MIB(56), 0 },                        // graphics
    { MIB(32), MIB(14), 0 },
    { MIB(128), MIB(28), 0 },
    { MIB(20), MIB(6), 0 },
    { MIB(228), MIB(40), 0 },                          // sound
    { MIB(48), MIB(18), 0 },
    { MIB(6), MIB(1), 0 },
    { MIB(1334), REST, 0 },                            // the level: models, textures, shaders, effects
};
static struct { uint32_t asks, gets, at; bool parent; uint32_t tail; } takes[] = {   // Allocate(size); same size twice: in this order
    // Only allocators above are made in these, so nothing touches them and they may overlap.
    { MIB(80), 0, 0, true, 0 }, { MIB(1530), 0, 0, true, 0 }, { MIB(749.5), 0, 0, true, 0 }, { MIB(32), 0, 0, true, 0 },
    { MIB(128), 0, 0, true, 0 }, { MIB(20), 0, 0, true, 0 }, { MIB(228), 0, 0, true, 0 }, { MIB(48), 0, 0, true, 0 }, { MIB(6), 0, 0, true, 0 },
    { MIB(96), 0, 0, false, 0 }, { MIB(424), 0, 0, false, 0 }, { MIB(8), 0, 0, false, 0 }, { MIB(8), 0, 0, false, 0 },   // for the GPU
    { MIB(96), MIB(24), 0, false, MIB(3) },         // the start and the end: numbers for the shaders, changed every frame
    { MIB(160), MIB(128), 0, false, 0 },               // part: the sound archive
    { MIB(64), MIB(2), 0, false, 0 },                  // part
};
#define N(a) (int)(sizeof(a) / sizeof *(a))
static uint32_t hole = 0x48000000;                  // where no memory is
static uint32_t root, root_block;                   // the first allocator
static uint64_t f_initb, f_align, f_free, f_left;
static int trace, heaps;
static struct { uint32_t owner, asks, size, least; } made[N(makes)];     // least: free bytes
static struct { uint32_t at, size, owner; } blocks[512];
static int nblocks;
static OsMutex lock = OS_MUTEX_INIT;

static void original(CPU *c, uint64_t fn) { recomp_lookup(fn)(c); }

static void noted(uint32_t owner, uint32_t at, uint32_t size, uint32_t caller) {
    if (!trace || size < 1 << 20) return;
    os_lock(&lock);
    fprintf(stderr, "arena: %#x allocates %.2f MiB at %#x (from %#x)\n", owner, size / 1048576.0, at, caller);
    if (nblocks < 512) { blocks[nblocks].at = at; blocks[nblocks].size = size; blocks[nblocks++].owner = owner; }
    os_unlock(&lock);
}
static void watch(CPU *c, uint32_t owner) {
    static uint64_t last;
    uint64_t now = os_now_ns();
    bool all = now - last > 10000000000ull;
    if (all) last = now;
    for (int k = 0; k < N(makes); k++) {
        if (!made[k].owner || (!all && made[k].owner != owner)) continue;
        uint32_t left = (uint32_t)hle_call(c, f_left, made[k].owner, 0, 0, 0);
        if (left < made[k].least) made[k].least = left;
        if (all) printf("heap: %.1f MiB (asked for %.1f): %.1f in use, at most %.1f\n", made[k].size / 1048576.0, made[k].asks / 1048576.0, (made[k].size - left) / 1048576.0, (made[k].size - made[k].least) / 1048576.0);
    }
}
static uint32_t gap, gap_end;
static uint32_t room(uint32_t *next, uint32_t size) {
    uint32_t *from = gap + size <= gap_end ? &gap : next, at = *from;
    *from += size;
    return at;
}
// Initialize: x0 allocator, x1 address, x2 size
static void place(CPU *c) {
    uint32_t size = (uint32_t)c->x[2];
    if (trace) fprintf(stderr, "arena: allocator %#x at %#x, %.2f MiB (from %#x)\n", (uint32_t)c->x[0], (uint32_t)c->x[1], size / 1048576.0, (uint32_t)c->x[30]);
    for (int k = 0; k < N(makes); k++) {
        if (makes[k].asks != size) continue;
        if (k == 0) {                               // addresses for everything, now that the heap exists
            uint32_t next = (uint32_t)c->x[1] + makes[0].gets;
            root = (uint32_t)c->x[0];
            root_block = (uint32_t)c->x[1];
            makes[0].at = root_block;
            for (int i = 0; i < N(takes); i++) {
                bool guard = takes[i].gets && getenv("ZLAU_GUARD");
                if (takes[i].tail && !guard) {      // what comes next goes between its start and its end, if it fits
                    takes[i].at = next;
                    gap = next + takes[i].gets;
                    gap_end = next + takes[i].asks - takes[i].tail;
                    next += takes[i].asks;
                    continue;
                }
                if (takes[i].gets && !guard) { takes[i].at = room(&next, takes[i].gets); continue; }
                takes[i].at = hole;
                hole += takes[i].parent ? 0x1000000 : (takes[i].asks + 0xFFFFF) & ~0xFFFFFu;
                if (guard) { gmem_protect(takes[i].at, atoi(getenv("ZLAU_GUARD")) > 1 ? takes[i].asks : takes[i].gets, GMEM_READ | GMEM_WRITE); next += takes[i].gets; }
                if (guard && takes[i].tail) gmem_protect(takes[i].at + takes[i].asks - takes[i].tail, takes[i].tail, GMEM_READ | GMEM_WRITE);
            }
            for (int i = 1; i < N(makes); i++) {
                if (makes[i].gets == REST) makes[i].gets = gmem_real_end - next;     // (the last one)
                makes[i].at = room(&next, makes[i].gets);
            }
            fprintf(stderr, "arena: %u MiB of memory, %u of it for the level\n", (unsigned)((gmem_real_end - ASPACE_BASE) >> 20), (unsigned)(makes[N(makes) - 1].gets >> 20));
        }
        if (!makes[k].at) { fprintf(stderr, "arena: two allocators of %.1f MiB\n", size / 1048576.0); exit(1); }
        c->x[1] = makes[k].at;
        c->x[2] = makes[k].gets;
        if (k) makes[k].at = 0;
        made[k].asks = size; made[k].size = makes[k].gets; made[k].least = makes[k].gets; made[k].owner = (uint32_t)c->x[0];
        return;
    }
    fprintf(stderr, "arena: unknown allocator of %#x bytes at %#x\n", size, (uint32_t)c->x[1]);
}
// (the one without the last argument goes on to this one)
static void initb(CPU *c) { place(c); original(c, f_initb); }

// Allocate: x0 allocator, x1 size, x2 alignment
static bool placed(CPU *c) {
    for (int k = 0; k < N(takes); k++) {
        if (takes[k].asks != (uint32_t)c->x[1] || !takes[k].at) continue;
        noted((uint32_t)c->x[0], takes[k].at, takes[k].asks, (uint32_t)c->x[30]);
        if (takes[k].at & ((uint32_t)c->x[2] - 1)) fprintf(stderr, "arena: %#x is not a multiple of %#x\n", takes[k].at, (uint32_t)c->x[2]);
        c->x[0] = takes[k].at;
        takes[k].at = 0;
        return true;
    }
    return false;
}
// (the one without an alignment goes on to this one)
static void align(CPU *c) {
    uint32_t owner = (uint32_t)c->x[0], size = (uint32_t)c->x[1], from = (uint32_t)c->x[30];
    if (size >= MIB(6) && placed(c)) return;
    original(c, f_align);
    if (!c->x[0] && size) fprintf(stderr, "arena: allocator %#x has no room for %u bytes (from %#x)\n", owner, (unsigned)size, from);
    noted(owner, (uint32_t)c->x[0], size, from);
    if (heaps && size >= 16384) watch(c, owner);
}
static void release(CPU *c) {
    os_lock(&lock);
    for (int k = 0; k < nblocks; k++)
        if (blocks[k].owner == (uint32_t)c->x[0] && blocks[k].at == (uint32_t)c->x[1]) { blocks[k] = blocks[--nblocks]; break; }
    os_unlock(&lock);
    if ((uint32_t)c->x[1] >= 0x48000000) { fprintf(stderr, "arena: a placed block at %#x was given back\n", (uint32_t)c->x[1]); return; }
    original(c, f_free);
}

void arena_report(void) {
    for (int k = 0; k < nblocks; k++) {
        uint32_t used = gmem_touched(blocks[k].at, blocks[k].size);
        fprintf(stderr, "block: %#x of %#x: %.2f MiB, %.2f touched\n", blocks[k].at, blocks[k].owner, blocks[k].size / 1048576.0, used / 1048576.0);
        if (used && used < blocks[k].size / 2) {
            uint32_t from = 0, last = 0;            // ranges of pages in use; gaps under 1 MiB are left out
            for (uint32_t o = 0; o < blocks[k].size; o += 0x1000) {
                if (!gmem_touched(blocks[k].at + o, 0x1000)) continue;
                if (last && o - last >= 1 << 20) { fprintf(stderr, "   +%#x..%#x\n", from, last); last = 0; }
                if (!last) from = o;
                last = o + 0x1000;
            }
            if (last) fprintf(stderr, "   +%#x..%#x\n", from, last);
        }
    }
}

void arena_init(const GameImage *img) {
    trace = getenv("ZLAU_TRACE_MEM") != NULL;
    heaps = getenv("ZLAU_HEAPS") != NULL;
    f_left = nso_find_symbol(img, "_ZNK2nn3mem17StandardAllocator16GetTotalFreeSizeEv");
    f_initb = nso_find_symbol(img, SA "10InitializeEPvmb");
    f_align = nso_find_symbol(img, SA "8AllocateEmm");
    f_free = nso_find_symbol(img, SA "4FreeEPv");
    hle_replace(f_initb, initb);
    hle_replace(f_align, align);
    hle_replace(f_free, release);
}
