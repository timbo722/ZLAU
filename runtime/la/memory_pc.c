/*
 * guest_memory.c - reserve the game's memory and change what may be done with each part of it.
 * Uses mmap/mprotect, which Linux and Android both have.
 *
 * From ZLAA (Copyright (c) 2026 timbo722, MIT: see licenses/ZLAA-LICENSE).
 * Changed for ZLAU: 4 GiB of addresses; no shared-memory files; built only for the PC.
 */
#define _GNU_SOURCE          /* mremap */
#include <stdlib.h>
#include "guest_memory.h"
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>


uint32_t gmem_real_end;
/* QEMU puts the program's stack here. The game never uses these addresses: arena.c gives out none between the
 * end of the real memory and 0x48000000. */
#define QEMU_STACK     0x40000000u
#define QEMU_STACK_END 0x41000000u
int gmem_reserve(void) {
    gmem_real_end = 0x08000000u + ((uint32_t)(getenv("ZLAU_MEMORY") ? atoi(getenv("ZLAU_MEMORY")) : 880) << 20);
    /* No access, and nothing set aside: only the addresses are kept for us, no RAM.
     * Touching a page we haven't opened up crashes immediately, which is what we want:
     * it means the game used an address it was never given. */
    /* A 32-bit test build (QEMU) uses the game's addresses as they are; its program is linked above them. */
    int is32 = sizeof(void *) == 4;
    void *at = is32 ? (void *)(uintptr_t)0x08000000u : NULL;
    size_t size = is32 ? 0xD5600000u : (size_t)guest_mem_size;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | (is32 ? MAP_FIXED : 0);
    void *p = mmap(at, is32 ? QEMU_STACK - 0x08000000u : size, PROT_NONE, flags, -1, 0);
    if (is32 && mmap((void *)(uintptr_t)QEMU_STACK_END, 0x08000000u + size - QEMU_STACK_END, PROT_NONE, flags, -1, 0) == MAP_FAILED) p = MAP_FAILED;
    if (p == MAP_FAILED) {
        perror("gmem_reserve: mmap");
        return -1;
    }
    g_guest_base = is32 ? NULL : p;
    return 0;
}

int gmem_protect(uint64_t addr, uint64_t size, int perm) {
    /* The phone's memory pages can be bigger than the Switch's 4 KiB (some Android systems use 16 KiB).
     * mprotect works on whole pages, so the range is widened to whole pages; callers set the most
     * open range last, so it wins where two ranges share a page. */
    uint64_t hp = (uint64_t)sysconf(_SC_PAGESIZE);
    uint64_t start = addr & ~(hp - 1), end = (addr + size + hp - 1) & ~(hp - 1);
    if (end > guest_mem_size || end < start) {
        fprintf(stderr, "gmem_protect: 0x%llx + 0x%llx is outside guest memory\n",
                (unsigned long long)addr, (unsigned long long)size);
        return -1;
    }
    if (sizeof(void *) == 4 && start < QEMU_STACK_END && end > QEMU_STACK) {
        int bad = start < QEMU_STACK ? gmem_protect(start, QEMU_STACK - start, perm) : 0;
        return bad | (end > QEMU_STACK_END ? gmem_protect(QEMU_STACK_END, end - QEMU_STACK_END, perm) : 0);
    }
    int prot = PROT_NONE;
    if (perm & GMEM_READ) prot |= PROT_READ;
    if (perm & GMEM_WRITE) prot |= PROT_READ | PROT_WRITE;
    if (mprotect(guest_mem + start, end - start, prot) != 0) {
        perror("gmem_protect: mprotect");
        return -1;
    }
    return 0;
}

int gmem_decommit(uint64_t addr, uint64_t size) {
    /* Putting fresh empty memory over the range drops the old pages (and their RAM).
     * Only whole pages can be dropped: where pages are bigger than 4 KiB, a page at the edge
     * that is shared with the neighbouring range is left as it is. With 4 KiB pages it is exact. */
    uint64_t hp = (uint64_t)sysconf(_SC_PAGESIZE);
    uint64_t start = (addr + hp - 1) & ~(hp - 1), end = (addr + size) & ~(hp - 1);
    if (addr + size > guest_mem_size || addr + size < addr) return -1;
    if (end <= start) return 0;
    void *p = mmap(guest_mem + start, end - start, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
    if (p == MAP_FAILED) {
        perror("gmem_decommit: mmap");
        return -1;
    }
    return 0;
}

int gmem_move(uint64_t dst, uint64_t src, uint64_t size) {
    uint64_t hp = (uint64_t)sysconf(_SC_PAGESIZE);
    if (dst + size > guest_mem_size || src + size > guest_mem_size || dst + size < dst || src + size < src)
        return -1;
    if (((dst | src | size) & (hp - 1)) == 0) {
        /* mremap moves the pages themselves: no copying, and pages never used stay free.
         * MREMAP_DONTUNMAP leaves src reserved (but empty) instead of leaving a gap there: in a
         * gap, memory another thread asks for (the GPU driver's, say) could be placed, and we
         * would later overwrite it. With src always reserved, nothing else can ever be placed
         * inside the game's memory. (Linux 5.7 or newer; otherwise we copy, below.) */
        void *p = mremap(guest_mem + src, size, size, MREMAP_MAYMOVE | MREMAP_FIXED | MREMAP_DONTUNMAP, guest_mem + dst);
        if (p != MAP_FAILED) return gmem_protect(src, size, GMEM_NONE);
        if (errno != EINVAL) {
            perror("gmem_move: mremap");
            return -1;
        }
    }
    /* Pages bigger than 4 KiB, or an older Linux: copy instead */
    if (gmem_protect(dst, size, GMEM_READ | GMEM_WRITE) != 0) return -1;
    memcpy(guest_mem + dst, guest_mem + src, size);
    return gmem_decommit(src, size);
}

uint32_t gmem_touched(uint32_t addr, uint32_t size) {
    uint32_t n = 0;
    uint8_t in;
    for (uint32_t a = addr & ~0xFFFu; a < addr + size && a >= (addr & ~0xFFFu); a += 0x1000)
        if (mincore(guest_mem + a, 0x1000, &in) == 0) n += in & 1;
    return n << 12;
}

/* How much of each 16 MiB of the heap was ever touched */
void gmem_report(void) {
    static uint8_t in[4096];
    uint64_t total = 0;
    for (uint64_t a = 0x08000000; a < 0xDD600000; a += (uint64_t)sizeof in << 12) {
        if (mincore(guest_mem + a, sizeof in << 12, in) != 0) continue;
        unsigned n = 0;
        for (size_t i = 0; i < sizeof in; i++) n += in[i] & 1;
        total += n;
        if (n) fprintf(stderr, "memory: %#010llx %5.1f of 16 MiB\n", (unsigned long long)a, n / 256.0);
    }
    fprintf(stderr, "memory: %llu MiB touched\n", (unsigned long long)(total >> 8));
}
