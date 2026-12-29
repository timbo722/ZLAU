/*
 * nso_loader.c - read the game's program files (NSO files) and unpack them into the game's memory.
 * Follows recompiler/nso_loader.py step by step; see there (and switchbrew.org/wiki/NSO)
 * for what the formats mean. Every position read from the files is checked against the file's
 * size, so damaged game files give an error message instead of a crash.
 *
 * From ZLAA (Copyright (c) 2026 timbo722, MIT: see licenses/ZLAA-LICENSE).
 * Changed for ZLAU: byte order; the check of the files is done against what this port was translated from.
 */
#include "nso_loader.h"
#include "guest_memory.h"
#include "recomp_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "loading.h"

static const char *const MODULE_ORDER[MAX_MODULES] = {
    "rtld", "main", "subsdk0", "subsdk1", "subsdk2", "subsdk3", "subsdk4",
    "subsdk5", "subsdk6", "subsdk7", "subsdk8", "subsdk9", "sdk",
};

#define FAIL(...) do { fprintf(stderr, "loader: " __VA_ARGS__); fputc('\n', stderr); goto fail; } while (0)

/* Numbers from a piece of memory, lowest byte first (a Wii U has the highest first) */
static uint32_t rd32(const uint8_t *p) { return le_ld32(p); }

/* What the translated code was made from: game 1.0.1 */
static const struct { const char *name; uint64_t base, size; uint8_t build_id[8]; } expected[] = {
#include "modules.inc"
};
#define N_EXPECTED (int)(sizeof expected / sizeof *expected)

/* One stretch of an open file, a piece at a time */
#define PIECE ((size_t)1 << 20)
static uint32_t work_done, work_all;                    /* (ZLAU) for the loading bar: bytes read and bytes unpacked */
void test_slow(int what);                              /* nvn/present.c: as slow as a console */
static void worked(const char *name, size_t n) { work_done += (uint32_t)n; loading_step(LOAD_PROGRAM, work_done, work_all, name); test_slow(0); }
static int read_at(FILE *f, long off, void *dst, size_t n, const char *name) {
    if (fseek(f, off, SEEK_SET) != 0) return -1;
    for (size_t k; n; n -= k, dst = (uint8_t *)dst + k) {
        k = n < PIECE ? n : PIECE;
        if (fread(dst, 1, k, f) != k) return -1;
        if (name) worked(name, k);
    }
    return 0;
}

/* LZ4 compression: a series of (bytes to copy as they are, then a repeat = copy `len` bytes
 * from `offset` bytes back in the output). Returns 0 if exactly dst_len bytes came out. */
static int lz4_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_len, const char *name) {
    size_t i = 0, o = 0, told = 0;
    while (i < src_len) {
        if (o - told >= PIECE) { worked(name, o - told); told = o; }
        uint8_t token = src[i++];
        size_t lit = token >> 4;
        if (lit == 15) {
            uint8_t b;
            do { if (i >= src_len) return -1; b = src[i++]; lit += b; } while (b == 255);
        }
        if (lit > src_len - i || lit > dst_len - o) return -1;
        memcpy(dst + o, src + i, lit);
        i += lit; o += lit;
        if (i >= src_len) break;                 /* the last piece has no repeat */
        if (src_len - i < 2) return -1;
        size_t offset = src[i] | ((size_t)src[i + 1] << 8);
        i += 2;
        size_t len = token & 15;
        if (len == 15) {
            uint8_t b;
            do { if (i >= src_len) return -1; b = src[i++]; len += b; } while (b == 255);
        }
        len += 4;
        if (offset == 0 || offset > o || len > dst_len - o) return -1;
        for (size_t k = 0; k < len; k++, o++)    /* byte by byte: a repeat may overlap the bytes it is writing */
            dst[o] = dst[o - offset];
    }
    worked(name, o - told);
    return o == dst_len ? 0 : -1;
}

int nso_load_exefs(const char *exefs_dir, uint64_t base, GameImage *out) {
    uint8_t *packed = NULL;
    FILE *f = NULL;
    memset(out, 0, sizeof *out);
    uint64_t addr = base;
    for (int k = 0; k < N_EXPECTED; k++) {             /* how much there is to do */
        char path[512];
        struct stat st;
        snprintf(path, sizeof path, "%s/%s", exefs_dir, expected[k].name);
        if (stat(path, &st) == 0) work_all += (uint32_t)st.st_size + (uint32_t)expected[k].size;
    }

    /* ---- 1. read every program file and place it in memory, in the fixed order ----
     * (a part at a time: the whole of main at once would need 20 MB more) */
    for (int k = 0; k < MAX_MODULES; k++) {
        char path[512];
        uint8_t h[0x100];
        snprintf(path, sizeof path, "%s/%s", exefs_dir, MODULE_ORDER[k]);
        f = fopen(path, "rb");
        if (!f) continue;                              /* most games have no subsdk2..9 */
        GameModule *m = &out->mods[out->count];
        snprintf(m->name, sizeof m->name, "%s", MODULE_ORDER[k]);
        if (read_at(f, 0, h, sizeof h, NULL) != 0 || memcmp(h, "NSO0", 4) != 0) FAIL("%s is not an NSO file", path);
        uint32_t flags = rd32(h + 0x0C);
        if (flags & 0x80) FAIL("%s uses zstd compression (firmware 22+ format), not supported", path);

        /* header: code at 0x10, read-only data at 0x20, data at 0x30 = (place in the file, place in memory, size) */
        uint64_t *offs[3] = { &m->text_off, &m->ro_off, &m->data_off };
        uint64_t *sizes[3] = { &m->text_size, &m->ro_size, &m->data_size };
        for (int s = 0; s < 3; s++) {
            *offs[s] = rd32(h + 0x14 + 0x10 * s);
            *sizes[s] = rd32(h + 0x18 + 0x10 * s);
        }
        m->bss_size = rd32(h + 0x3C);
        memcpy(m->build_id, h + 0x40, 32);
        m->dynstr_off = rd32(h + 0x90);
        m->dynsym_off = rd32(h + 0x98);
        m->dynsym_size = rd32(h + 0x9C);
        m->base = addr;
        m->size = (m->data_off + m->data_size + m->bss_size + GUEST_PAGE - 1) & ~(GUEST_PAGE - 1);
        if (m->ro_off < m->text_off + m->text_size || m->data_off < m->ro_off + m->ro_size)
            FAIL("%s: segments overlap", path);
        if (gmem_protect(m->base, m->size, GMEM_READ | GMEM_WRITE) != 0) goto fail;

        for (int s = 0; s < 3; s++) {
            uint32_t file_off = rd32(h + 0x10 + 0x10 * s), comp = rd32(h + 0x60 + 4 * s);
            uint8_t *dst = guest_mem + (uint32_t)(m->base + *offs[s]);
            if ((flags >> s) & 1) {
                if (!(packed = malloc(comp + 1))) FAIL("no memory for %s", path);
                if (read_at(f, (long)file_off, packed, comp, m->name) != 0) FAIL("%s is truncated", path);
                if (lz4_decompress(packed, comp, dst, (size_t)*sizes[s], m->name) != 0)
                    FAIL("%s: segment %d failed to decompress (damaged dump?)", path, s);
                free(packed);
                packed = NULL;
            } else if (read_at(f, (long)file_off, dst, (size_t)*sizes[s], m->name) != 0) FAIL("%s is truncated", path);
        }
        fclose(f);
        f = NULL;
        addr += m->size;
        out->count++;
    }
    if (out->count == 0) FAIL("no NSO modules (main, sdk, rtld, ...) found in %s", exefs_dir);

    /* ---- 2. are these the files the code was generated from? ---- */
    int same = out->count == N_EXPECTED;
    for (int k = 0; same && k < out->count; k++) {
        const GameModule *m = &out->mods[k];
        same = strcmp(m->name, expected[k].name) == 0 && m->base == expected[k].base && m->size == expected[k].size &&
               memcmp(m->build_id, expected[k].build_id, 8) == 0;
    }
    if (!same) FAIL("the program files in %s are not the ones this port was made from (game 1.0.1)", exefs_dir);

    /* Addresses inside the files aren't fixed up here: like the Switch, we leave that to rtld (the
     * game's own loader), which runs first. (rtld fills in links to other files only when they are
     * first used, and checks that their slots still hold the original values, so they must not be
     * filled in ahead of time.) kernel_init() sets the final access rights. */
    return 0;

fail:
    free(packed);
    if (f) fclose(f);
    return -1;
}

/* One entry of the table of names (24 bytes): where its name is (4), kind (1), other (1), section (2), address (8),
 * size (8). Section 0 means "not in this file" (it comes from another file). */
uint64_t nso_find_symbol(const GameImage *img, const char *name) {
    size_t len = strlen(name);
    for (int k = 0; k < img->count; k++) {
        const GameModule *m = &img->mods[k];
        uint64_t sym = m->base + m->ro_off + m->dynsym_off, str = m->base + m->ro_off + m->dynstr_off;
        for (uint64_t i = 0; i < m->dynsym_size / 24; i++) {
            const uint8_t *e = guest_mem + (uint32_t)(sym + 24 * i);
            uint16_t shndx;
            uint64_t value;
            shndx = le_ld16(e + 6);
            value = le_ld64(e + 8);
            const char *s = (const char *)guest_mem + (uint32_t)(str + rd32(e));
            if (shndx != 0 && strncmp(s, name, len + 1) == 0) return m->base + value;
        }
    }
    return 0;
}
