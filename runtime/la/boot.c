// Start-up, in the order ZLAA found the game needs.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "boot.h"
#include "arena.h"
#include "hand.h"
#include "guest_memory.h"
#include "hle.h"
#include "kernel.h"
#include "links.h"
#ifdef __WIIU__
#include "main_wiiu.h"
#endif
#include "loading.h"
#include "movie.h"
#include "nvn/nvn.h"
#include "romfs.h"
#include "steps.h"
#include "letters.h"
#include "pace.h"
#include "heard.h"
#include <stdio.h>

extern uint32_t g_simd_arena_size;
extern void (*g_simd_oob_log)(uint32_t kind, uint32_t ea, uint64_t pc, uint64_t lr);
static void outside(uint32_t kind, uint32_t ea, uint64_t pc, uint64_t lr) {
    fprintf(stderr, "\naccess of kind %u at %#x, outside the game's memory (pc %#llx, from %#llx)\n", (unsigned)kind, (unsigned)ea,
            (unsigned long long)pc, (unsigned long long)lr);
    kernel_dump_state();
    exit(1);
}

// rtld's first instructions: they read the numbers that follow a call by its return address, so the translator
// left them out. x1: the main thread's handle.
static void rtld_start(CPU *c) {
    c->x[19] = (uint32_t)c->x[1];
    c->x[30] = ASPACE_BASE + 0x18;
    recomp_call_addr(c, ASPACE_BASE + 0x1C);
}
static void rtld_after(CPU *c) {
    c->x[0] = c->x[30];
    c->x[30] = ASPACE_BASE + 0x16A8;
    recomp_call_addr(c, ASPACE_BASE + 0x16AC);
}

void svc_shared_memory_place(CPU *c);
void hle_longjmp(CPU *c);
int boot(const char *exefs, const char *romfs, const char *overlay) {
    static GameImage image;
    if (!gmem_real_end && gmem_reserve() != 0) return -1;
#ifdef __WIIU__
    g_simd_arena_size = gmem_real_end - (uint32_t)GUEST_LO;         // nothing else there stops a wrong address
#else
    g_simd_arena_size = (uint32_t)(HEAP_BASE + HEAP_SIZE - GUEST_LO);
#endif
    g_simd_oob_log = outside;
    if (nso_load_exefs(exefs, ASPACE_BASE, &image) != 0) return -1;
    printf("loader: %d program files loaded\n", image.count);
    loading_step(LOAD_LIST, 0, 0, NULL);
    if (romfs_open_layers(romfs, &overlay, overlay != NULL, NULL, NULL, NULL) != 0) return -1;
    loading_step(LOAD_LINKS, 0, 0, NULL);
    if (kernel_init(exefs, &image) != 0) return -1;
    hle_init(&image);
    hle_replace_symbol("_ZN2nn2os6detail25SharedMemoryImplByHorizon3MapEPPvjS3_mNS0_16MemoryPermissionE", svc_shared_memory_place);
    hle_replace_symbol("longjmp", hle_longjmp);
    hle_replace_symbol("_longjmp", hle_longjmp);
    hle_replace(ASPACE_BASE, rtld_start);
    hle_replace(ASPACE_BASE + 0x16A0, rtld_after);
    links_init(&image);
    nvn_init();
    movie_init(&image);
    arena_init(&image);
#ifdef __WIIU__
    frees_begin();                                       // (after the arena, whose functions it calls)
#endif
    hand_init();
    steps_init();
    letters_init();
    pace_init();
    heard_init();
    loading_step(LOAD_GAME, 0, 0, NULL);
    return kernel_start_main();
}
