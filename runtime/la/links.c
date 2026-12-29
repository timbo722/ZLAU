// The calls between the game's program files. Its linker (rtld) looks each one up on first use, with help from two registers
// that the fast form of the translated code doesn't set. So all of them are looked up at the first such call.
// ZLAU_LINKS=check: leave them to rtld, and at the end compare what it found with what we would have (links_check).
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "links.h"
#include "guest_memory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint32_t base, jmprel, count, symtab, strtab; } Links;
static Links mods[MAX_MODULES];
static int nmods;
static struct { uint32_t name, addr; } *table;              // open addressing; name: where the text is
static uint32_t mask;

static uint32_t hash(const char *s) { uint32_t h = 2166136261u; while (*s) h = (h ^ (uint8_t)*s++) * 16777619u; return h; }
static const char *text(uint32_t a) { return (const char *)guest_mem + a; }
static uint32_t lookup(const char *name) {
    for (uint32_t k = hash(name) & mask; table[k].name; k = (k + 1) & mask) if (!strcmp(text(table[k].name), name)) return table[k].addr;
    return 0;
}

void links_init(const GameImage *img) {
    uint32_t nsyms = 0;
    for (int k = 0; k < img->count; k++) nsyms += img->mods[k].dynsym_size / 24;
    for (mask = 1024; mask < nsyms * 2; mask *= 2) {}
    if (!(table = calloc(mask--, sizeof *table))) { fprintf(stderr, "links: no memory\n"); exit(1); }
    for (int k = 0; k < img->count; k++) {
        const GameModule *m = &img->mods[k];
        uint32_t base = (uint32_t)m->base, mod0 = base + g_ld32(base + 4), ro = base + (uint32_t)m->ro_off;
        uint32_t sym = ro + m->dynsym_off, str = ro + m->dynstr_off;
        for (uint32_t i = 0; i < m->dynsym_size / 24; i++) {
            uint32_t e = sym + 24 * i, info = g_ld32(e + 4), value = g_ld32(e + 8);
            if (!(info >> 16) || !((info >> 4) & 15) || !g_ld32(e)) continue;                  // undefined, or not public
            uint32_t name = str + g_ld32(e), h = hash(text(name)) & mask;
            while (table[h].name && strcmp(text(table[h].name), text(name))) h = (h + 1) & mask;
            if (!table[h].name) { table[h].name = name; table[h].addr = base + value; }        // the first file that has it
        }
        Links *l = &mods[nmods];
        *l = (Links){ .base = base, .symtab = sym, .strtab = str };
        if (g_ld32(mod0) != 0x30444F4D) continue;                                              // "MOD0"
        for (uint32_t d = mod0 + g_ld32(mod0 + 4); g_ld64(d); d += 16) {
            uint32_t v = (uint32_t)g_ld64(d + 8);
            if (g_ld64(d) == 23) l->jmprel = base + v;
            if (g_ld64(d) == 2) l->count = v / 24;
        }
        if (l->jmprel) nmods++;
    }
}

static bool first_entry(uint32_t a) { return a >= 0x08000000 && a < 0x0BA32000 && g_ld32(a) == 0xA9BF7BF0; }   // (how that entry always starts)
static void each(bool check) {
    uint32_t done = 0, unknown = 0, differ = 0;
    for (int k = 0; k < nmods; k++)
        for (uint32_t i = 0; i < mods[k].count; i++) {
            uint32_t r = mods[k].jmprel + 24 * i, at = mods[k].base + g_ld32(r), now = g_ld32(at);
            if (g_ld32(r + 8) != 0x402 || first_entry(now) == check) continue;
            const char *name = text(mods[k].strtab + g_ld32(mods[k].symtab + 24 * g_ld32(r + 12)));
            uint32_t a = lookup(name);
            if (!a) { unknown++; continue; }
            done++;
            if (!check) g_st64(at, a);
            else if (a != now) { differ++; fprintf(stderr, "links: %s: rtld %#x, ours %#x\n", name, (unsigned)now, (unsigned)a); }
        }
    if (check) printf("links: %u found by rtld as by us, %u not; %u without a name we know\n", (unsigned)(done - differ), (unsigned)differ, (unsigned)unknown);
    else printf("links: %u calls between program files looked up, %u left\n", (unsigned)done, (unsigned)unknown);
}
static bool checking(void) { const char *s = getenv("ZLAU_LINKS"); return s && !strcmp(s, "check"); }
void links_first_use(void) {
    static bool done;
    if (done) return;
    done = true;
    if (!checking()) each(false);
}
void links_check(void) { if (checking() && table) each(true); }
