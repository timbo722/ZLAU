// Before the game starts: are the 64-bit numbers that several cores change (runtime/core/cpu_atomics.c) right on this machine, and how long do they take?
// Six threads, two on each core with different priorities, all change the same numbers. About a second.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "cpu.h"
#include "guest_memory.h"
#include "hand.h"
#include "main_wiiu.h"
#include "os.h"
#include "rt.h"
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <stdio.h>
#include <string.h>

extern uint32_t g_simd_arena_size;
#define ROUNDS 20000
static uint8_t place[128] __attribute__((aligned(64)));
static volatile uint32_t torn, last_torn;                       // values seen half changed, and in which round the last one
extern uint32_t g_atomics_careful;
static uint32_t base;                                           // the address that "place" has for those functions
static void setup(Cpu *c) { memset(c, 0, sizeof *c); c->mem = place - base; c->excl_addr = ~0ull; }

static int adder(int argc, void *argv) {                        // both halves always change together: x * 0x100000001
    (void)argv;
    static Cpu cpus[6];
    Cpu *c = &cpus[argc];
    setup(c);
    for (int k = 0; k < ROUNDS; k++) {
        uint64_t v;
        do v = ldx64(c, base); while (stx64(c, base, v + 0x100000001ull));
        if ((uint32_t)v != (uint32_t)(v >> 32)) torn++;
        rc64(c->mem, base + 64, k % 4 == 3 ? -1 : 1);           // counting up and down, and the ordinary way in between
        if (k % 2) do v = ldx64(c, base + 64); while (stx64(c, base + 64, v + 1));
        stl64(c, base + 8, (uint64_t)(uint32_t)k * 0x100000001ull);
        v = lda64(c, base + 8);
        if ((uint32_t)v != (uint32_t)(v >> 32)) { torn++; if ((uint32_t)k > last_torn) last_torn = (uint32_t)k; }
    }
    return 0;
}
// One core writes eight numbers and then says so with one of those 64-bit numbers; another must never see the word before the numbers.
#define PASSES 30000
static volatile uint32_t letter[8] __attribute__((aligned(64))), out_of_order;
static int sender(int argc, void *argv) {
    (void)argc; (void)argv;
    static Cpu c;
    setup(&c);
    for (uint32_t k = 1; k <= PASSES; k++) {
        for (int i = 0; i < 8; i++) letter[i] = k;
        stl64(&c, base + 24, k);
    }
    return 0;
}
static int receiver(int argc, void *argv) {
    (void)argc; (void)argv;
    static Cpu c;
    setup(&c);
    for (uint64_t k = 0; k < PASSES;) {
        k = lda64(&c, base + 24);
        for (int i = 7; i >= 0; i--) if (letter[i] < k) out_of_order++;
    }
    return 0;
}
float __real___ieee754_sqrtf(float x), __ieee754_sqrtf(float x);
static bool others_right(OSThread *t, uint8_t (*stack)[8192]) {
    stl64(&(Cpu){ .mem = place - base }, base + 24, 0);
    OSCreateThread(&t[0], receiver, 0, NULL, stack[0] + sizeof stack[0], sizeof stack[0], 10, OS_THREAD_ATTRIB_AFFINITY_CPU0);
    OSCreateThread(&t[1], sender, 0, NULL, stack[1] + sizeof stack[1], sizeof stack[1], 10, OS_THREAD_ATTRIB_AFFINITY_CPU2);
    OSResumeThread(&t[0]); OSResumeThread(&t[1]);
    OSJoinThread(&t[0], NULL); OSJoinThread(&t[1], NULL);
    uint32_t bad = 0, n = 0;
    for (uint32_t u = 0x3F800000u; u < 0x40800000u; u += 509, n++) {
        union { uint32_t u; float f; } a = { u }, x = { .f = __ieee754_sqrtf(a.f) }, y = { .f = __real___ieee754_sqrtf(a.f) };
        bad += x.u != y.u;
    }
    printf("write order: %u of %u wrong; square roots: %u of %u wrong\n", (unsigned)out_of_order, PASSES, (unsigned)bad, (unsigned)n);
    return !out_of_order && !bad;
}
void atomics_check(void) {
    static OSThread t[6];
    static uint8_t stack[6][8192] __attribute__((aligned(16)));
    static Cpu c;
    uint32_t was = g_simd_arena_size;
    base = (uint32_t)GUEST_LO + 64;
    g_simd_arena_size = 4096;
    memset(place, 0, sizeof place);
    setup(&c);
    OSTime from = OSGetSystemTime();
    for (int k = 0; k < 10000; k++) { uint64_t v = ldx64(&c, base + 16); stx64(&c, base + 16, v + 1); }
    unsigned ns = (unsigned)(OSTicksToNanoseconds(OSGetSystemTime() - from) / 10000);
    static OsMutex m;
    os_mutex_init(&m);
    from = OSGetSystemTime();
    for (int k = 0; k < 10000; k++) { os_lock(&m); os_unlock(&m); }
    unsigned ns_mutex = (unsigned)(OSTicksToNanoseconds(OSGetSystemTime() - from) / 10000);
    from = OSGetSystemTime();
    for (int k = 0; k < 10000; k++) rc64(c.mem, base + 16, 1);
    unsigned ns_count = (unsigned)(OSTicksToNanoseconds(OSGetSystemTime() - from) / 10000);
    printf("atomics: read and write %u ns, count one up %u ns, one mutex %u ns\n", ns, ns_count, ns_mutex);
    bool ok = false;
    for (int careful = 0; careful < 2 && !ok; careful++) {
        g_atomics_careful = (uint32_t)careful;
        memset(place, 0, sizeof place);
        torn = last_torn = 0;
        stl64(&c, base + 64, 5);
        from = OSGetSystemTime();
        for (int k = 0; k < 6; k++) OSCreateThread(&t[k], adder, k, NULL, stack[k] + sizeof stack[k], sizeof stack[k], 10 + k, (OSThreadAttributes)(1 << k % 3));
        for (int k = 5; k >= 0; k--) OSResumeThread(&t[k]);
        for (int k = 0; k < 6; k++) OSJoinThread(&t[k], NULL);
        uint64_t all = lda64(&c, base);
        uint64_t counted = lda64(&c, base + 64), right = 6ull * ROUNDS + 5;                   // (+1 +1 +1 -1, and +1 every other time)
        ok = all == 6ull * ROUNDS * 0x100000001ull && !torn && counted == right;
        if (counted != right) printf("atomics: counted %llu, not %llu\n", (unsigned long long)counted, (unsigned long long)right);
        printf("atomics%s: %s: sum %llx, %u torn (last in round %u of %u), %u ms with 6 threads\n", careful ? " (careful)" : "", ok ? "right" : "WRONG",
               (unsigned long long)all, (unsigned)torn, (unsigned)last_torn, ROUNDS, (unsigned)OSTicksToMilliseconds(OSGetSystemTime() - from));
    }
    ok = others_right(t, stack) && ok;
    g_simd_arena_size = was;
    if (!ok) wiiu_ended(4);
}

// How long things take that lie scattered in memory, 2 cache lines each: following pointers from one to the next, going by a list, and the same
// while asking for what comes some steps later (hand.c does that). Uses the game's memory, before the game does.
void memory_check(void) {
    enum { N = 6000, FAR = 16 << 20, OTHER = 6 << 20 };
    if (gmem_real_end - GUEST_LO < FAR + OTHER + 65536) return;
    uint8_t *m = guest_mem + (uint32_t)GUEST_LO, *other = m + FAR, *list = other + OTHER;
    uint32_t *at = (uint32_t *)list, r = 1, sum = 0;
    for (uint32_t k = 0; k < N; k++) { r = r * 1103515245u + 12345u; at[k] = k * (FAR / N & ~127u) + (r >> 16 & 7) * 256; }
    for (uint32_t k = N - 1; k > 0; k--) { r = r * 1103515245u + 12345u; uint32_t o = (r >> 8) % (k + 1), a = at[k]; at[k] = at[o]; at[o] = a; }
    for (uint32_t k = 0; k < N; k++) *(uint32_t *)(m + at[k]) = k + 1 < N ? at[k + 1] : ~0u;
    printf("scattered memory, ns for each:");
    unsigned best = ~0u;
    int steps = 0;
    for (int how = -1; how <= 8; how += how < 4 ? 1 : 2) {
        for (uint32_t k = 0; k < OTHER; k += 32) sum += *(volatile uint32_t *)(other + k);       // (nothing of it left in the caches)
        OSTime from = OSGetSystemTime();
        if (how < 0) for (uint32_t a = at[0]; a != ~0u; a = *(volatile uint32_t *)(m + a)) sum += *(volatile uint32_t *)(m + a + 64);
        else for (uint32_t k = 0; k < N; k++) {
            if (how && k + (uint32_t)how < N) { const uint8_t *q = m + at[k + (uint32_t)how]; __builtin_prefetch(q); __builtin_prefetch(q + 64); }
            sum += *(volatile uint32_t *)(m + at[k]) + *(volatile uint32_t *)(m + at[k] + 64);
        }
        unsigned ns = (unsigned)(OSTicksToNanoseconds(OSGetSystemTime() - from) / N);
        if (how < 0) printf(" following %u", ns); else if (!how) printf(", by a list %u", ns); else printf(", %d ahead %u", how, ns);
        if (how >= 0 && ns < best) { best = ns; steps = how; }
    }
    extern uint32_t own_total;
    if (own_total < 960u << 20 && !getenv("ZLAU_AHEAD")) hand_ahead = steps;   // (an emulator's memory says nothing)
    printf(": %d ahead it is (%u)\n", hand_ahead, (unsigned)sum & 1);
    // copy_memory (leaf.c) against memmove: all alignments, many sizes, overlapping too; then its speed with nothing in the caches
    unsigned bad = 0;
    copy_lines = true;
    uint8_t *want = other + 8192;
    for (uint32_t k = 0; k < 8192; k++) m[k] = (uint8_t)(r = r * 1103515245u + 12345u, r >> 16);
    for (uint32_t k = 0; k < 4000; k++) {
        r = r * 1103515245u + 12345u;
        uint32_t to = 32 + (r >> 8 & 63), src = (k & 1 ? 0 : 4096) + (r >> 14 & 63), n = r >> 20 & (k & 2 ? 255 : 2047);
        uint8_t *one = other, *two = want;
        memcpy(one, m, 8192); memcpy(two, m, 8192);
        copy_memory(one + to, one + src, n);
        memmove(two + to, two + src, n);
        if (memcmp(one, two, 8192)) bad++;
    }
    unsigned us[2];
    for (int how = 0; how < 2; how++) {
        for (uint32_t k = 0; k < OTHER; k += 32) sum += *(volatile uint32_t *)(other + k);
        OSTime from = OSGetSystemTime();
        for (uint32_t k = 0; k < 256; k++) (how ? copy_memory : memmove)(m + k * 8192, m + (8 << 20) + k * 8192, 2048);
        us[how] = (unsigned)OSTicksToMicroseconds(OSGetSystemTime() - from);
    }
    const char *choice = getenv("ZLAU_COPY");                   // 0 or 1: don't go by the time
    copy_lines = !bad && (choice ? *choice == '1' : own_total < 960u << 20 && us[1] < us[0]);
    printf("copying: %s; 512 KiB in pieces of 2 KiB: memmove %u us, ours %u us: %s\n", bad ? "WRONG" : "right", us[0], us[1], copy_lines ? "ours" : "memmove");
    memset(m, 0, FAR + OTHER + N * 4);
}
