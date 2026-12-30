// What runtime/core needs to know about a thread of the game: where its last calls through pointers led, and its core.
// GPL-3.0: see LICENSE. Not written for ZLAU first: CREDITS.md says where it is from. Changed for ZLAU in December 2026:
// only the memory for calls is kept; ZLAU's own threads (runtime/la)
// starts its KThread with this struct.
#pragma once
#include <stdint.h>

#include "rt.h"

// Each thread remembers where its calls through pointers led, so that the function needn't be searched for again (dispatch.c).
// 2,048 places (16 KiB) for the main thread, 512 (4 KiB) for the others.
// Each address can be in two places next to each other, so that two functions called by turns don't push each other out.
#define DISPATCH_CACHE_WAYS        2u
#define DISPATCH_CACHE_SIZE        2048u
#define DISPATCH_CACHE_MASK        (DISPATCH_CACHE_SIZE - 1u)
#define DISPATCH_CACHE_WORKER_SIZE 512u
#define DISPATCH_CACHE_WORKER_MASK (DISPATCH_CACHE_WORKER_SIZE - 1u)

// The first of the two places for an address.
// Some more of its bits are mixed in, so that all places get used.
static inline uint32_t dcache_hash(uint32_t a32, uint32_t mask) {
    return ((((a32 >> 4) << 1) ^ ((a32 & 0xCu) << 6)) & mask);
}

typedef struct DispatchCacheEntry {
    uint32_t addr;
    GuestFn  fn;
} DispatchCacheEntry;

typedef struct KThreadHead {
    DispatchCacheEntry *dcache;      // where calls through pointers led
    uint32_t            dcache_mask; // how many places there are, less one
    int                 core;        // the Switch core (0..2) the game asked for
} KThreadHead;
