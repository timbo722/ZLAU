// Functions of the game that the Wii U's samples show to be busy, written again by hand. The translated ones stay in the program:
// ZLAU_HAND=0 uses those, for comparing; ZLAU_HAND=check compares while it runs (slow). Calls to a function here go through the table of
// functions (tools/m5/hand.json tells gen.py which), so that it can be replaced.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "hand.h"
#include "guest_memory.h"
#include "hle.h"
#include "timing.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void rt_call(CPU *c, uint32_t target, uint32_t lr);
static int mode = 1;                                    // 0: the game's own, 2: check
int hand_ahead = 4;                                     // so many steps ahead memory is asked for (check_wiiu.c measures what is best)
#define SOON(a) __builtin_prefetch(guest_mem + (uint32_t)(a))

// ---- 0x8fb0b80: tell everyone who listens to a signal
// The signal: +0x8 the first group, +0x10 the tree of groups (its address is also "the end"), +0x18 how many groups, +0x50.. what to change
// when this is over (+0x70: how many), +0xf0 whether it is being told right now. A group: a node of the tree, +0x28 its listeners, +0x38 the
// first, +0x40 how many. A listener: +0 the next, +0x20 room for a function object, +0x40 where that is, +0x50 what is still going on from
// the last time (a std::future; the game waits for a group's before it tells the next group). A function object: +0 its methods (+0x30: call
// it; x8: where the std::future goes), +8 what it belongs to.
//
// Mabe Village has 2,500 to 3,000 listeners in one signal and tells 4,800 per frame. 7 of 10 are one of four functions that look at one flag of
// their object and nearly always do nothing. All the time went into waiting for memory: 4 or 5 pieces for each listener (real Wii U: 6 to 7 ms
// per frame in the village and on the overworld). So the listeners are kept here a second time, side by side, with all that is needed to
// know what to do; for those four only the flag is fetched. The lists change in three functions only (add, remove, forget a tree), which make the
// copy be made again. The Wii U waits for one piece of memory at a time (asking ahead gains nothing), so the copy is small: 4 bytes for each
// (`quick`: the object and the kind), the rest is only looked at for those that are called. More than a third of the listeners never do anything (0x905fda0): they aren't kept.

enum { ANY, NOTHING, DRAWN, DRAW, PLACE };
typedef struct { uint32_t listener, function, object, code; RecompFunc run; uint8_t kind, going; } Listener;      // code: the game's address of run
typedef struct { uint32_t node, first, count, from, kept; } Group;       // count: in the game's list, kept: in ours
typedef struct Signal {
    struct Signal *next;
    uint32_t at, first, groups, count, room, told, made;
    Group *group;
    uint32_t *quick;                                    // in order: object | kind (objects lie at multiples of 8)
    Listener *all;                                      // in order, too: first those of the kind ANY, from `others` on the rest
    uint32_t others;
    const void *thread;
    bool stale, busy;
} Signal;
static Signal *signals[64];
static volatile uint32_t forgotten;                     // trees thrown away since the start
static uint32_t n_told, n_made, n_kind[5], n_other, n_wrong;
static RecompFunc f_tell, f_add, f_remove, f_forget, f_wait, f_after;

static Signal *find(uint32_t at) {
    Signal *s = signals[(at >> 4 ^ at >> 10) % 64];
    while (s && s->at != at) s = s->next;
    return s;
}
static uint32_t next_group(uint32_t g) {
    uint32_t r = g_ld32(g + 8), p;
    if (r) { while ((p = g_ld32(r))) r = p; return r; }
    while (g_ld32(p = g_ld32(g + 0x10)) != g) g = p;
    return p;
}
static uint8_t kind_of(uint32_t code) {
    return code == 0x905fda0 ? NOTHING : code == 0x9054130 ? DRAWN : code == 0x90543b0 ? DRAW : code == 0x905fff0 ? PLACE : ANY;
}
static bool make(Signal *s) {
    uint32_t end = s->at + 0x10, groups = 0, n = 0;
    for (uint32_t g = g_ld32(s->at + 8); g != end; g = next_group(g)) { groups++; n += g_ld32(g + 0x40); }
    if (groups > s->groups || !s->group) {
        free(s->group);
        if (!(s->group = malloc((groups + 4) * sizeof *s->group))) return false;
    }
    s->groups = groups;
    if (n + 16 > s->room || !s->all) {                  // (16: looked at in advance, past the end)
        free(s->all); free(s->quick);
        s->room = n + n / 4 + 32;
        s->all = malloc(s->room * sizeof *s->all);
        s->quick = malloc(s->room * sizeof *s->quick);
        if (!s->all || !s->quick) { free(s->all); free(s->quick); s->all = NULL; s->quick = NULL; s->room = 0; return false; }
    }
    s->first = g_ld32(s->at + 8);
    uint32_t k = 0, i = 0, seen = 0, any = 0, rest = s->room;                    // (the rest from the end backwards, turned round below)
    for (uint32_t g = s->first; g != end; g = next_group(g), k++) {
        s->group[k] = (Group){ g, g_ld32(g + 0x38), g_ld32(g + 0x40), i, 0 };
        for (uint32_t l = g_ld32(g + 0x38); l; l = g_ld32(l), seen++) {
            uint32_t f = g_ld32(l + 0x40);
            if (!f || seen >= n) return false;             // (an empty function: the game's own code complains better)
            uint32_t code = g_ld32(g_ld32(f) + 0x30);
            if (kind_of(code) == NOTHING && !g_ld32(l + 0x50)) continue;
            Listener e = { l, f, g_ld32(f + 8), code, recomp_lookup(code), kind_of(code), g_ld32(l + 0x50) != 0 };
            if (e.going || (e.object & 7)) e.kind = ANY;
            s->all[e.kind == ANY ? any++ : --rest] = e;
            s->quick[i++] = (e.object & ~7u) | e.kind;
        }
        s->group[k].kept = i - s->group[k].from;
    }
    if (seen != n) return false;
    for (uint32_t a = rest, b = s->room - 1; a < b; a++, b--) { Listener t = s->all[a]; s->all[a] = s->all[b]; s->all[b] = t; }
    s->others = rest;
    for (uint32_t j = 0; j < 16; j++) s->quick[i + j] = NOTHING;
    s->count = i;
    s->made = forgotten;
    s->stale = false;
    n_made++;
    return true;
}
static bool fits(const Signal *s) {
    if (s->stale || s->made != forgotten || g_ld32(s->at + 8) != s->first || g_ld32(s->at + 0x18) != s->groups) return false;
    for (uint32_t k = 0; k < s->groups; k++)
        if (g_ld32(s->group[k].node + 0x38) != s->group[k].first || g_ld32(s->group[k].node + 0x40) != s->group[k].count) return false;
    return true;
}
static void check(const Signal *s) {
    uint32_t end = s->at + 0x10, i = 0, bad = 0, any = 0, rest = s->others;
    for (uint32_t g = g_ld32(s->at + 8); g != end; g = next_group(g))
        for (uint32_t l = g_ld32(g + 0x38); l; l = g_ld32(l)) {
            uint32_t q = s->quick[i], f = g_ld32(l + 0x40);
            const Listener *e = &s->all[(q & 7) == ANY ? any : rest];
            if (kind_of(g_ld32(g_ld32(f) + 0x30)) == NOTHING && !g_ld32(l + 0x50) && !(i < s->count && e->listener == l)) continue;
            i++;
            if ((q & 7) == ANY) any++; else rest++;
            if ((q & 7) != e->kind || (q & ~7u) != (e->object & ~7u)) bad++;
            if (i > s->count || e->listener != l || e->function != f || e->object != g_ld32(f + 8) || e->code != g_ld32(g_ld32(f) + 0x30) || e->going != (g_ld32(l + 0x50) != 0)) bad++;
        }
    if (bad || i != s->count) { if (n_wrong++ < 20) printf("hand: signal %#x: %u of %u listeners aren't as remembered (%u)\n", (unsigned)s->at, (unsigned)bad, (unsigned)i, (unsigned)s->count); }
}

// ZLAU_HAND=check: is an object's flag looked at more than once in one signal, by whom, and is it still the same then?
static struct { uint32_t object, flags, signal, group, calls; } seen_flag[4096];
static uint32_t n_look, n_first, n_again, n_changed, n_same_group, n_no_call, n_lost, n_pair[5][5], n_calls, n_signal;
static uint8_t seen_kind[4096];
static void looked(uint32_t o, uint32_t kind, uint32_t group) {
    uint32_t flags = g_ld32(o + 0x40), h = (o >> 3 ^ o >> 14) % 4096, tries = 0;
    n_look++;
    while (seen_flag[h].signal == n_signal && seen_flag[h].object != o && ++tries < 64) h = (h + 1) % 4096;
    if (tries == 64) { n_lost++; return; }
    if (seen_flag[h].signal == n_signal && seen_flag[h].object == o) {
        n_again++; n_pair[seen_kind[h]][kind]++;
        n_changed += seen_flag[h].flags != flags;
        n_same_group += seen_flag[h].group == group;
        n_no_call += seen_flag[h].calls == n_calls;
    } else n_first++;
    seen_flag[h].object = o; seen_flag[h].flags = flags; seen_flag[h].signal = n_signal; seen_flag[h].group = group; seen_flag[h].calls = n_calls; seen_kind[h] = (uint8_t)kind;
}
static void tell(CPU *c) {
    uint32_t self = (uint32_t)c->x[0];
    const void *thread = kthread_current();
    static bool was_off;
    const bool off = AB_OFF("hand");
    if (off != was_off) { was_off = off; forgotten++; }     // (what is remembered may be old by now)
    if (off) { f_tell(c); return; }
    Signal *s = find(self);
    if (!s && (s = calloc(1, sizeof *s))) {
        uint32_t h = (self >> 4 ^ self >> 10) % 64;
        s->at = self; s->thread = thread; s->stale = true;
        s->next = signals[h];                           // (only added to, at the front, by the threads that tell)
        signals[h] = s;
    }
    if (!s || s->thread != thread || s->busy || (!fits(s) && !make(s))) { n_other++; f_tell(c); return; }
    n_told++;
    if (mode == 2) { check(s); n_signal++; }
    s->busy = true;
    const uint64_t sp = c->sp, x30 = c->x[30];
    const uint32_t slot = (uint32_t)sp - 0xc0 + 8;
    c->sp = sp - 0xc0;
    g_st8(self + 0xf0, 1);
    Listener *any = s->all, *rest = s->all + s->others;
    for (uint32_t k = 0; k < s->groups; k++) {
        const Group g = s->group[k];
        uint32_t going = 0;
        for (const uint32_t *q = &s->quick[g.from], *end = q + g.kept; q < end; q++) {
            uint32_t kind = *q & 7, o = *q & ~7u, flags;
            Listener *e = kind == ANY ? any++ : rest++;
            n_kind[kind]++;
            if (mode == 2 && kind > NOTHING) looked(o, kind, k);
            switch (kind) {
            case NOTHING: continue;
            case DRAWN:                                 // 0x9054130
                if ((g_ld32(o + 0x40) & 0x40001017) == 0x1017) g_st8(o + 0x2f9, 0);
                continue;
            case DRAW:                                  // 0x90543b0
                flags = g_ld32(o + 0x40);
                if ((flags & 0x40000817) != 0x817 || g_ld8(o + 0x2f9) || g_ld8(o + 0x2fa) != 1) continue;
                break;
            case PLACE:                                 // 0x905fff0
                if ((g_ld32(o + 0x40) & 0x40000217) != 0x217 || !g_ld8(o + 0x2ec)) continue;
                break;
            }
            c->x[0] = e->function;
            c->x[8] = slot;
            n_calls++;
            if (e->run) { c->x[30] = 0x8fb0bfc; e->run(c); }
            else rt_call(c, e->code, 0x8fb0bfc);
            uint64_t now = g_ld64(slot);
            if (!now && !e->going) continue;
            // something goes on in another thread, or did the last time: as the game does it
            uint64_t before = g_ld64(e->listener + 0x50);
            g_st64(slot, 0);
            g_st64(slot + 0x70, before);
            g_st64(e->listener + 0x50, now);
            c->x[0] = slot + 0x70;
            rt_call(c, g_ld32(0x9c96aa8), 0x8fb0c18);   // ~future
            e->going = g_ld64(e->listener + 0x50) != 0;
            going += e->going;
        }
        if (going) { c->x[0] = self; c->x[1] = g.node + 0x28; c->x[30] = 0x8fb0d0c; f_wait(c); }
    }
    s->busy = false;
    g_st8(self + 0xf0, 0);
    if (g_ld64(self + 0x70)) {                          // what was asked for meanwhile
        g_st64(slot + 0x38, 0x9c35478); g_st64(slot + 0x40, self);
        c->x[0] = slot + 0x38;
        c->x[30] = 0x8fb0cb4;
        f_after(c);
    }
    c->sp = sp;
    c->x[30] = x30;
}
static void add(CPU *c) { Signal *s = find((uint32_t)c->x[0]); if (s) s->stale = true; f_add(c); }
static void take_away(CPU *c) { Signal *s = find((uint32_t)c->x[1]); if (s) s->stale = true; f_remove(c); }
static void forget(CPU *c) { if ((uint32_t)c->x[0]) forgotten++; f_forget(c); }

// ---- 0x93df990: one step of building a tree of boxes (what may touch what). A helper of the main thread does it while that one waits
// x0: the node: +0 its box (least x y z, greatest x y z), +0x18 its two children, side by side, +0x20 the first of its things in the list, +0x24 how many.
// x1: +0 so many may stay together, +8 the things' boxes (24 bytes each), +0x10 their centers (12 bytes each). x2: counts nodes. x3: gives two
// new nodes (0x93df690). x4: the list: numbers of things.
// The box around all; then, if they are too many: the axis on which their centers are spread most, and those beyond the middle of the box
// to the front of the list. The game reads all centers three times, each from its place in memory; here they are fetched once. The
// sums are made in the same order and precision, so that the same tree comes out.
typedef union { uint32_t u; float f; } Word;
static uint32_t n_split, n_leaf, n_split_other, n_split_wrong;
static RecompFunc f_split, f_two_nodes;
static inline uint32_t swapped(const uint32_t *p) { return __builtin_bswap32(*p); }
static inline int32_t in_order(uint32_t v) { return (int32_t)(v ^ (uint32_t)((int32_t)v >> 31) >> 1); }      // as integers these compare like the numbers, -0 before 0; and back
enum { KEEP = 0, LEAVE = 0xffffffff };
// How many come to the front of the list (KEEP: they stay together, LEAVE: nothing done, the game's own code is to do it). The list and box are as in game memory
static uint32_t split_things(uint32_t *list, uint32_t count, uint32_t most, uint32_t boxes, uint32_t centers, uint32_t box[6]) {
    Word few[3 * 512], *at = few;
    int32_t low[3] = { INT32_MAX, INT32_MAX, INT32_MAX }, high[3] = { INT32_MIN, INT32_MIN, INT32_MIN };
    const bool split = count > most;
    uint32_t odd = 0;
    if (split && count > 512 && !(at = malloc(count * 3 * sizeof *at))) return LEAVE;
    for (uint32_t k = 0; k < count; k++) {
        const uint32_t thing = swapped(&list[k]), *b = (const uint32_t *)(guest_mem + (uint32_t)(boxes + 24 * thing));
        for (int j = 0; j < 3; j++) {
            const uint32_t l = swapped(b + j), h = swapped(b + 3 + j);
            odd |= (l & 0x7fffffff) > 0x7f800000 || (h & 0x7fffffff) > 0x7f800000;                               // (not a number)
            const int32_t lo = in_order(l), hi = in_order(h);
            if (lo < low[j]) low[j] = lo;
            if (hi > high[j]) high[j] = hi;
        }
        if (split) {
            const uint32_t *m = (const uint32_t *)(guest_mem + (uint32_t)(centers + 12 * thing));
            for (int j = 0; j < 3; j++) at[3 * k + j].u = swapped(m + j);
        }
    }
    uint32_t front = LEAVE;
    if (odd) goto done;
    Word l[3], h[3];
    for (int j = 0; j < 3; j++) {
        l[j].u = (uint32_t)in_order((uint32_t)low[j]); h[j].u = (uint32_t)in_order((uint32_t)high[j]);
        box[j] = __builtin_bswap32(l[j].u); box[3 + j] = __builtin_bswap32(h[j].u);
    }
    front = KEEP;
    if (!split) goto done;
    float x = at[0].f, y = at[1].f, z = at[2].f;
    for (uint32_t k = 1; k < count; k++) { x += at[3 * k].f; y += at[3 * k + 1].f; z += at[3 * k + 2].f; }
    const float part = 1.0f / (float)count;
    x *= part; y *= part; z *= part;
    float a = 0, b = 0, c = 0;
    for (uint32_t k = 0; k < count; k++) {
        const float p = at[3 * k].f - x, q = at[3 * k + 1].f - y, r = at[3 * k + 2].f - z;
        a += p * p; b += q * q; c += r * r;
    }
    const float rest = 1.0f / (float)(count - 1);
    a *= rest; b *= rest; c *= rest;
    int axis = b > a;
    if (c > (axis ? b : a)) axis = 2;
    const float middle = (l[axis].f + h[axis].f) * 0.5f;
    for (uint32_t k = 0; k < count; k++)
        if (at[3 * k + axis].f > middle) { uint32_t t = list[front]; list[front++] = list[k]; list[k] = t; }
    if (!front || front == count) front = count >> 1;
done:
    if (at != few) free(at);
    return front;
}
static void split(CPU *c) {
    const uint32_t node = (uint32_t)c->x[0], what = (uint32_t)c->x[1], counter = (uint32_t)c->x[2];
    const uint32_t first = g_ld32(node + 0x20), count = g_ld32(node + 0x24), most = g_ld32(what), from = (uint32_t)c->x[4] + 4 * first;
    uint32_t *list = (uint32_t *)(guest_mem + from), box[6], front;
    static bool was_off;
    if (AB_OFF("boxes") != was_off) was_off = !was_off;
    if (!count || !most || was_off) { n_split_other++; f_split(c); return; }
    if (mode == 2) {                                    // the game's own does it; the same here on a copy, and compare
        uint32_t *copy = malloc(4 * count);
        if (!copy) { f_split(c); return; }
        memcpy(copy, list, 4 * count);
        front = split_things(copy, count, most, g_ld32(what + 8), g_ld32(what + 0x10), box);
        f_split(c);
        const uint32_t two = (uint32_t)c->x[0];
        if (front == LEAVE) n_split_other++;
        else {
            if (front) n_split++; else n_leaf++;
            if (memcmp(copy, list, 4 * count) || memcmp(box, guest_mem + node, sizeof box) || (front ? g_ld32(node + 0x18) != two || g_ld32(two + 0x24) != front || g_ld32(two + 0x48) != first + front : two != node))
                if (n_split_wrong++ < 20) printf("hand: node %#x with %u things isn't split the same: %u\n", (unsigned)node, (unsigned)count, (unsigned)front);
        }
        free(copy);
        return;
    }
    front = split_things(list, count, most, g_ld32(what + 8), g_ld32(what + 0x10), box);
    if (front == LEAVE) { n_split_other++; f_split(c); return; }
    memcpy(guest_mem + node, box, sizeof box);
    if (front == KEEP) { n_leaf++; return; }
    n_split++;
    c->x[0] = c->x[3];
    c->x[30] = 0x93dfbd0;
    f_two_nodes(c);
    const uint32_t two = (uint32_t)c->x[0];
    g_st64(node + 0x18, c->x[0]);
    g_st32(counter, g_ld32(counter) + 2);
    g_st32(two + 0x20, first); g_st32(two + 0x24, front);
    g_st32(two + 0x48, first + front); g_st32(two + 0x4c, count - front);
}

void hand_report(void) {
    if (!mode || !getenv("ZLAU_HAND")) return;
    printf("hand: %u signals told, %u lists made, %u left to the game; listeners: %u any, %u nothing, %u drawn, %u draw, %u place; %u wrong\n", (unsigned)n_told, (unsigned)n_made, (unsigned)n_other,
        (unsigned)n_kind[ANY], (unsigned)n_kind[NOTHING], (unsigned)n_kind[DRAWN], (unsigned)n_kind[DRAW], (unsigned)n_kind[PLACE], (unsigned)n_wrong);
    if (n_look) {
        printf("hand: flags: %u looks, %u first in their signal, %u again (%u changed since, %u in the same group, %u with no call between), %u lost\n", (unsigned)n_look, (unsigned)n_first, (unsigned)n_again,
               (unsigned)n_changed, (unsigned)n_same_group, (unsigned)n_no_call, (unsigned)n_lost);
        for (int a = DRAWN; a <= PLACE; a++) for (int b = DRAWN; b <= PLACE; b++) if (n_pair[a][b]) printf("hand: flags: kind %d, then kind %d: %u\n", a, b, (unsigned)n_pair[a][b]);
    }
    printf("hand: tree of boxes: %u nodes split, %u kept, %u left to the game; %u wrong\n", (unsigned)n_split, (unsigned)n_leaf, (unsigned)n_split_other, (unsigned)n_split_wrong);
    n_split = n_leaf = n_split_other = 0;
    n_told = n_made = n_other = 0;
    memset(n_kind, 0, sizeof n_kind);
}
static bool own(uint32_t at, RecompFunc *was, HleFunc now) {
    *was = recomp_lookup(at);
    if (!*was) printf("hand: %#x isn't there\n", (unsigned)at);
    return *was && (!now || !hle_replace(at, now));
}
void hand_init(void) {
    const char *e = getenv("ZLAU_HAND");
    mode = !e ? 1 : !strcmp(e, "check") ? 2 : atoi(e);
    if (getenv("ZLAU_AHEAD")) hand_ahead = atoi(getenv("ZLAU_AHEAD"));
    if (hand_ahead > 15) hand_ahead = 15;
    if (!mode) return;
    if (own(0x8fb0e00, &f_wait, NULL) && own(0x8fb1d10, &f_after, NULL) &&
        own(0x8037240, &f_add, add) && own(0x80e8af0, &f_remove, take_away) && own(0x8fb0870, &f_forget, forget)) own(0x8fb0b80, &f_tell, tell);
    const char *b = getenv("ZLAU_BOXES");               // 0: the game's own
    if ((!b || atoi(b)) && own(0x93df690, &f_two_nodes, NULL)) own(0x93df990, &f_split, split);
}
