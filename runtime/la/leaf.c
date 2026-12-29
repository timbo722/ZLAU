// The C library functions translated code calls directly (AArch64 arguments in x0..x2).
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include <string.h>
#include "cpu.h"

#define P(i) (c->mem + (uint32_t)c->x[i])
#ifdef __WIIU__
#include "main_wiiu.h"
// Copying whole cache lines (32 bytes): what will be overwritten isn't fetched first (the instruction dcbz), and what comes next is asked for in time (dcbt).
// Whether that is any faster than memmove is measured at the start (check_wiiu.c).
bool copy_lines;
void *copy_memory(void *to, const void *from, size_t n) {
    uint8_t *d = to;
    const uint8_t *s = from;
    if (n < 96 || !copy_lines || (((uintptr_t)d ^ (uintptr_t)s) & 3) || (uintptr_t)d - (uintptr_t)s < n || (uintptr_t)s - (uintptr_t)d < n) return memmove(d, s, n);
    size_t first = -(uintptr_t)d & 31;
    if (first) { memmove(d, s, first); d += first; s += first; n -= first; }
    size_t lines = n / 32;
    n &= 31;
    double a, b, e, f;
    const int ahead = 96, none = 0;
    __asm__ volatile("mtctr %[lines]\n"
        "1: dcbt %[ahead], %[s]\n dcbz %[none], %[d]\n"
        "lfd %[a], 0(%[s])\n lfd %[b], 8(%[s])\n lfd %[e], 16(%[s])\n lfd %[f], 24(%[s])\n addi %[s], %[s], 32\n"
        "stfd %[a], 0(%[d])\n stfd %[b], 8(%[d])\n stfd %[e], 16(%[d])\n stfd %[f], 24(%[d])\n addi %[d], %[d], 32\n"
        "bdnz 1b"
        : [s] "+b"(s), [d] "+b"(d), [a] "=&d"(a), [b] "=&d"(b), [e] "=&d"(e), [f] "=&d"(f)
        : [lines] "r"(lines), [ahead] "b"(ahead), [none] "r"(none) : "ctr", "memory");
    if (n) memmove(d, s, n);
    return to;
}
// Clearing whole cache lines without fetching them first
static void *clear_memory(void *to, int value, size_t n) {
    uint8_t *d = to;
    if (n < 128 || (uint8_t)value || !copy_lines) return memset(d, value, n);
    size_t first = -(uintptr_t)d & 31;
    if (first) { memset(d, 0, first); d += first; n -= first; }
    for (size_t lines = n / 32; lines; lines--, d += 32) __asm__ volatile("dcbz 0, %0" : : "r"(d) : "memory");
    if (n & 31) memset(d, 0, n & 31);
    return to;
}
#else
#define copy_memory memmove
#define clear_memory memset
#endif
void hle_memcpy(Cpu *c)  { copy_memory(P(0), P(1), (size_t)c->x[2]); }
void hle_memmove(Cpu *c) { copy_memory(P(0), P(1), (size_t)c->x[2]); }
void hle_memset(Cpu *c)  { clear_memory(P(0), (int)c->x[1], (size_t)c->x[2]); }
static uint64_t sign(int r) { return (uint32_t)(r < 0 ? -1 : r > 0); }
void hle_memcmp(Cpu *c)  { c->x[0] = sign(memcmp(P(0), P(1), (size_t)c->x[2])); }
void hle_bcmp(Cpu *c)    { c->x[0] = memcmp(P(0), P(1), (size_t)c->x[2]) != 0; }
void hle_strlen(Cpu *c)  { c->x[0] = strlen((const char *)P(0)); }
void hle_strcmp(Cpu *c)  { c->x[0] = sign(strcmp((const char *)P(0), (const char *)P(1))); }
void hle_strncmp(Cpu *c) { c->x[0] = sign(strncmp((const char *)P(0), (const char *)P(1), (size_t)c->x[2])); }
void hle_memchr(Cpu *c)  { const uint8_t *r = memchr(P(0), (int)(uint8_t)c->x[1], (size_t)c->x[2]); c->x[0] = r ? (uint64_t)(r - c->mem) : 0; }
