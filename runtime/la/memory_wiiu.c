// guest_memory.h on the Wii U: one block of real memory from 0x08000000 to gmem_real_end. There is no protection.
// Higher addresses are given out too (arena.c, svc.c), but nothing may read or write there.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "guest_memory.h"
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>

#define LOW 0x08000000u
uint32_t gmem_real_end;
// A strip of known bytes on both sides of the game's memory. If the game's code ever writes past an end, it shows here first.
#define EDGE 0x10000u
#define EDGE_BYTE 0xE7
static uint8_t *edges[2];
bool gmem_edges_ok(void) {
    for (int e = 0; e < 2 && edges[e]; e++) for (uint32_t k = 0; k < EDGE; k += 4) if (*(uint32_t *)(edges[e] + k) != EDGE_BYTE * 0x01010101u) return false;
    return true;
}
uint32_t own_total;                                             // all the C library can ever have
int gmem_reserve(void) {
    // ZLAU_HOG: MiB to take away, so that Cemu has as little as the console (it gives about 103 more)
    static void *volatile hog;
    if (getenv("ZLAU_HOG") && !(hog = malloc((size_t)atoi(getenv("ZLAU_HOG")) << 20))) printf("memory: ZLAU_HOG failed\n");
    uint32_t keep = (uint32_t)(getenv("ZLAU_KEEP") ? atoi(getenv("ZLAU_KEEP")) : 240) << 20;       // for ourselves: textures, targets, stacks, file lists
    uint32_t most = (uint32_t)(getenv("ZLAU_MEMORY") ? atoi(getenv("ZLAU_MEMORY")) : 880) << 20;
    uint32_t free_now = 1024u << 20;                                // the C library holds all memory: see what it can give
    void *all = NULL;
    while (free_now && !(all = memalign(0x10000, free_now))) free_now -= 1u << 20;
    own_total = mallinfo().arena;
    free(all);
    uint32_t size = free_now > keep ? (free_now - keep) & ~0xFFFFFu : 0;
    if (size > most) size = most;
    if (size > 2 * EDGE) size -= 0x100000;
    uint8_t *p = size ? memalign(0x10000, size + 2 * EDGE) : NULL;
    printf("memory: %u MiB free, %u for the game at %p\n", (unsigned)(free_now >> 20), (unsigned)(size >> 20), (void *)p);
    if (!p) return -1;
    memset(p, EDGE_BYTE, size + 2 * EDGE);
    edges[0] = p; edges[1] = p + EDGE + size;
    p += EDGE;
    memset(p, 0, size);
    g_guest_base = p - LOW;
    gmem_real_end = LOW + size;
    return 0;
}
static uint32_t inside(uint64_t addr, uint64_t size) {          // how much of it is real memory
    return addr < LOW || addr >= gmem_real_end ? 0 : size > gmem_real_end - addr ? (uint32_t)(gmem_real_end - addr) : (uint32_t)size;
}
int gmem_protect(uint64_t addr, uint64_t size, int perm) { (void)addr; (void)size; (void)perm; return 0; }
int gmem_decommit(uint64_t addr, uint64_t size) {
    uint32_t n = inside(addr, size);
    if (n) memset(guest_mem + (uint32_t)addr, 0, n);
    return 0;
}
int gmem_move(uint64_t dst, uint64_t src, uint64_t size) {
    if (inside(dst, size) != size || inside(src, size) != size) {
        fprintf(stderr, "memory: %#llx can't move to %#llx\n", (unsigned long long)src, (unsigned long long)dst);
        return -1;
    }
    memmove(guest_mem + (uint32_t)dst, guest_mem + (uint32_t)src, size);
    return 0;
}
uint32_t gmem_touched(uint32_t addr, uint32_t size) { (void)addr; (void)size; return 0; }
void gmem_report(void) {}
