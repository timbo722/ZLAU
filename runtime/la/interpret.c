// Runs functions of the game that were not translated. All of them together do not fit in one Wii U program (about 150,000), so tools/m5/lists.py
// picks those that are likely to be needed, and when the game calls another one, its original instructions are read from the game's memory and
// carried out here one by one. That is many times slower, but it happens rarely. Each of these functions is named in the log
// once, so that it can go on the list. Every instruction means the same as in recompiler/lifter.py.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "interpret.h"
#include "os.h"
#include "rt.h"
#include "simd.h"
#include <stdio.h>
#include "interpret_forms.h"                                   // made by tools/m5/interpret.py: vector_do and its tables

#ifndef FETCH
#define FETCH(pc) LD32(pc)                                    // (the tests bring their own)
#endif
#define BITS(at, n) (w >> (at) & ((1u << (n)) - 1))
static inline int64_t sext(uint32_t v, int n) { return (int32_t)(v << (32 - n)) >> (32 - n); }
static inline uint64_t X(const Cpu *c, uint32_t r) { return r == 31 ? 0 : c->x[r]; }
static inline uint64_t XS(const Cpu *c, uint32_t r) { return r == 31 ? c->sp : c->x[r]; }
static inline void set(Cpu *c, uint32_t sf, uint32_t r, uint64_t v) { if (r != 31) c->x[r] = sf ? v : (uint32_t)v; }
static inline void set_sp(Cpu *c, uint32_t sf, uint32_t r, uint64_t v) { if (!sf) v = (uint32_t)v; if (r == 31) c->sp = v; else c->x[r] = v; }

static bool holds(const Cpu *c, uint32_t cond) {
    switch (cond) {
    case 0: return COND_EQ(c); case 1: return COND_NE(c); case 2: return COND_CS(c); case 3: return COND_CC(c);
    case 4: return COND_MI(c); case 5: return COND_PL(c); case 6: return COND_VS(c); case 7: return COND_VC(c);
    case 8: return COND_HI(c); case 9: return COND_LS(c); case 10: return COND_GE(c); case 11: return COND_LT(c);
    case 12: return COND_GT(c); case 13: return COND_LE(c);
    }
    return true;
}
static uint64_t ones(uint32_t n) { return n >= 64 ? ~0ull : (1ull << n) - 1; }
static uint64_t repeat(uint64_t v, uint32_t size) { for (; size < 64; size *= 2) v |= v << size; return v; }
static uint64_t add(Cpu *c, uint32_t sf, uint32_t sub, uint32_t flags, uint64_t a, uint64_t b) {
    if (!flags) return sub ? a - b : a + b;
    if (sf) return sub ? subs64(c, a, b) : adds64(c, a, b);
    return sub ? subs32(c, (uint32_t)a, (uint32_t)b) : adds32(c, (uint32_t)a, (uint32_t)b);
}
static uint64_t shifted(uint32_t sf, uint64_t v, uint32_t kind, uint32_t n) {
    if (sf) return kind == 0 ? v << n : kind == 1 ? v >> n : kind == 2 ? (uint64_t)((int64_t)v >> n) : ROR64(v, n);
    uint32_t u = (uint32_t)v;
    return kind == 0 ? u << n : kind == 1 ? u >> n : kind == 2 ? (uint32_t)((int32_t)u >> n) : ROR32(u, n);
}
static uint64_t extended(uint64_t v, uint32_t kind) {
    switch (kind) {
    case 0: return (uint8_t)v; case 1: return (uint16_t)v; case 2: return (uint32_t)v;
    case 4: return (uint64_t)(int8_t)v; case 5: return (uint64_t)(int16_t)v; case 6: return (uint64_t)(int32_t)v;
    }
    return v;
}

static bool with_number(Cpu *c, uint32_t w, uint32_t pc) {      // data processing with a number in the instruction
    uint32_t sf = w >> 31, rd = BITS(0, 5), rn = BITS(5, 5), size = sf ? 64 : 32;
    switch (BITS(23, 3)) {
    case 0: case 1: {                                           // adr, adrp
        int64_t n = sext(BITS(5, 19) << 2 | BITS(29, 2), 21);
        set(c, 1, rd, sf ? (uint64_t)((int64_t)(pc & ~0xFFFu) + n * 4096) : (uint64_t)((int64_t)pc + n));
        return true;
    }
    case 2: {                                                   // add, sub
        uint64_t n = (uint64_t)BITS(10, 12) << (BITS(22, 1) * 12), v = add(c, sf, BITS(30, 1), BITS(29, 1), XS(c, rn), n);
        if (BITS(29, 1)) set(c, sf, rd, v); else set_sp(c, sf, rd, v);
        return true;
    }
    case 4: {                                                   // and, orr, eor, ands: the number is a repeated, turned run of ones
        uint32_t s = BITS(10, 6), r = BITS(16, 6), len = 31 - (uint32_t)__builtin_clz((BITS(22, 1) << 6 | (~s & 63)) | 1u);
        if (!len || (!sf && BITS(22, 1))) return false;
        uint32_t e = 1u << len; s &= e - 1; r &= e - 1;
        if (s == e - 1) return false;
        uint64_t n = ones(s + 1), a = X(c, rn), v;
        if (r) n = (n >> r | n << (e - r)) & ones(e);
        n = repeat(n, e);
        switch (BITS(29, 2)) {
        case 0: v = a & n; break;
        case 1: v = a | n; break;
        case 2: v = a ^ n; break;
        default: set(c, sf, rd, sf ? logic64(c, a & n) : logic32(c, (uint32_t)(a & n))); return true;
        }
        set_sp(c, sf, rd, v);
        return true;
    }
    case 5: {                                                   // movn, movz, movk
        uint32_t at = BITS(21, 2) * 16;
        uint64_t n = (uint64_t)BITS(5, 16) << at;
        if (at >= size) return false;
        switch (BITS(29, 2)) {
        case 0: set(c, sf, rd, ~n); return true;
        case 2: set(c, sf, rd, n); return true;
        case 3: set(c, sf, rd, (X(c, rd) & ~(0xFFFFull << at)) | n); return true;
        }
        return false;
    }
    case 6: {                                                   // sbfm, bfm, ubfm
        uint32_t r = BITS(16, 6), s = BITS(10, 6), op = BITS(29, 2);
        if (BITS(22, 1) != sf || op == 3 || r >= size || s >= size) return false;
        uint64_t a = sf ? X(c, rn) : (uint32_t)X(c, rn), turned = shifted(sf, a, 3, r);
        uint64_t part = r ? ones(s + 1) >> r | ones(s + 1) << (size - r) : ones(s + 1);    // the bits that come from the source ...
        uint64_t low = ones(((s - r) & (size - 1)) + 1);         // ... and up to where the result is made of them
        if (op == 2) set(c, sf, rd, turned & part & low);
        else if (op == 0) set(c, sf, rd, (a >> s & 1 ? ~low : 0) | (turned & part & low));
        else set(c, sf, rd, (X(c, rd) & ~(part & low)) | (turned & part & low));
        return true;
    }
    case 7: {                                                   // extr
        uint32_t n = BITS(10, 6); uint64_t hi = X(c, rn), lo = X(c, BITS(16, 5));
        if (!sf) { hi = (uint32_t)hi; lo = (uint32_t)lo; }
        set(c, sf, rd, n ? lo >> n | hi << (size - n) : lo);
        return true;
    }
    }
    return false;
}

static bool with_registers(Cpu *c, uint32_t w) {
    uint32_t sf = w >> 31, rd = BITS(0, 5), rn = BITS(5, 5), rm = BITS(16, 5), size = sf ? 64 : 32;
    uint64_t a = X(c, rn), b = X(c, rm);
    if (!BITS(28, 1)) {
        uint32_t n = BITS(10, 6);
        if (!BITS(24, 1)) {                                     // and, orr, eor, ands with a shifted register
            if (n >= size) return false;
            b = shifted(sf, b, BITS(22, 2), n);
            if (BITS(21, 1)) b = ~b;
            switch (BITS(29, 2)) {
            case 0: set(c, sf, rd, a & b); break;
            case 1: set(c, sf, rd, a | b); break;
            case 2: set(c, sf, rd, a ^ b); break;
            case 3: set(c, sf, rd, sf ? logic64(c, a & b) : logic32(c, (uint32_t)(a & b))); break;
            }
            return true;
        }
        if (!BITS(21, 1)) {                                     // add, sub with a shifted register
            if (BITS(22, 2) == 3 || n >= size) return false;
            set(c, sf, rd, add(c, sf, BITS(30, 1), BITS(29, 1), a, shifted(sf, b, BITS(22, 2), n)));
            return true;
        }
        if (BITS(22, 2)) return false;                          // ... or an extended one
        uint64_t v = add(c, sf, BITS(30, 1), BITS(29, 1), XS(c, rn), extended(b, BITS(13, 3)) << BITS(10, 3));
        if (BITS(29, 1)) set(c, sf, rd, v); else set_sp(c, sf, rd, v);
        return true;
    }
    if (BITS(24, 1)) {                                          // three sources
        uint64_t to = X(c, BITS(10, 5)), v;
        if (BITS(29, 2)) return false;
        switch (BITS(21, 3)) {
        case 0: v = a * b; break;
        case 1: v = (uint64_t)((int64_t)(int32_t)a * (int32_t)b); break;
        case 5: v = (uint64_t)(uint32_t)a * (uint32_t)b; break;
        case 2: set(c, 1, rd, smulh64(a, b)); return true;
        case 6: set(c, 1, rd, umulh64(a, b)); return true;
        default: return false;
        }
        set(c, BITS(21, 3) ? 1 : sf, rd, BITS(15, 1) ? to - v : to + v);
        return true;
    }
    uint32_t sub = BITS(30, 1), cond = BITS(12, 4);
    switch (BITS(21, 4)) {
    case 0:                                                     // adc, sbc
        if (BITS(29, 1)) set(c, sf, rd, sf ? sub ? sbcs64(c, a, b) : adcs64(c, a, b) : sub ? sbcs32(c, (uint32_t)a, (uint32_t)b) : adcs32(c, (uint32_t)a, (uint32_t)b));
        else set(c, sf, rd, sf ? sub ? sbc64(c, a, b) : adc64(c, a, b) : sub ? sbc32(c, (uint32_t)a, (uint32_t)b) : adc32(c, (uint32_t)a, (uint32_t)b));
        return true;
    case 2:                                                     // ccmp, ccmn
        if (holds(c, cond)) add(c, sf, sub, 1, a, BITS(11, 1) ? rm : b);
        else c->nzcv = (uint64_t)BITS(0, 4) << 28;
        return true;
    case 4:                                                     // csel, csinc, csinv, csneg
        if (BITS(11, 1)) return false;
        if (!holds(c, cond)) { a = sub ? ~b : b; if (BITS(10, 1)) a++; }
        set(c, sf, rd, a);
        return true;
    case 6: break;
    default: return false;
    }
    uint32_t op = BITS(10, 6);
    if (sub) {                                                  // one source
        if (rm) return false;
        uint32_t u = (uint32_t)a;
        switch (op) {
        case 0: a = sf ? rbit64(a) : rbit32(u); break;
        case 1: a = sf ? rev16_64(a) : rev16_32(u); break;
        case 2: a = sf ? rev32_64(a) : __builtin_bswap32(u); break;
        case 3: if (!sf) return false; a = __builtin_bswap64(a); break;
        case 4: a = sf ? clz64(a) : clz32(u); break;
        case 5: a = sf ? cls64(a) : cls32(u); break;
        default: return false;
        }
        set(c, sf, rd, a);
        return true;
    }
    uint32_t n = (uint32_t)b & (size - 1);
    switch (op) {
    case 2: a = sf ? udiv64(a, b) : udiv32((uint32_t)a, (uint32_t)b); break;
    case 3: a = sf ? sdiv64(a, b) : sdiv32((uint32_t)a, (uint32_t)b); break;
    case 8: case 9: case 10: case 11: a = shifted(sf, a, op - 8, n); break;
    default:
        if (op < 16 || op > 23 || ((op & 3) == 3) != sf) return false;
        a = op & 4 ? CRC32C((uint32_t)a, b, 1 << (op & 3)) : CRC32((uint32_t)a, b, 1 << (op & 3)); sf = 0;
    }
    set(c, sf, rd, a);
    return true;
}

static uint64_t load(Cpu *c, uint32_t size, uint64_t ea) { return size == 0 ? LD8(ea) : size == 1 ? LD16(ea) : size == 2 ? LD32(ea) : LD64(ea); }
static void store(Cpu *c, uint32_t size, uint64_t ea, uint64_t v) {
    switch (size) { case 0: ST8(ea, v); break; case 1: ST16(ea, v); break; case 2: ST32(ea, v); break; default: ST64(ea, v); }
}
static bool memory(Cpu *c, uint32_t w, uint32_t pc) {
    uint32_t size = BITS(30, 2), rt = BITS(0, 5), rn = BITS(5, 5);
    if (BITS(27, 3) == 3 && !BITS(24, 2)) {                     // from an address near the instruction
        uint32_t ea = pc + (uint32_t)sext(BITS(5, 19), 19) * 4;
        if (BITS(26, 1)) { if (size == 3) return false; v_ld(c, 2 + size, rt, ea); return true; }
        if (size < 3) set(c, 1, rt, size == 0 ? LD32(ea) : size == 1 ? LD64(ea) : (uint64_t)(int32_t)LD32(ea));
        return true;
    }
    if (BITS(24, 6) == 8) {                                     // load and store exclusive, acquire, release
        uint64_t ea = XS(c, rn), v = X(c, rt);
        if (BITS(21, 1)) return false;
        if (!BITS(23, 1)) {
            if (BITS(22, 1)) set(c, 1, rt, size == 0 ? ldx8(c, ea) : size == 1 ? ldx16(c, ea) : size == 2 ? ldx32(c, ea) : ldx64(c, ea));
            else set(c, 0, BITS(16, 5), size == 0 ? stx8(c, ea, v) : size == 1 ? stx16(c, ea, v) : size == 2 ? stx32(c, ea, v) : stx64(c, ea, v));
        } else if (BITS(22, 1)) set(c, 1, rt, size == 0 ? lda8(c, ea) : size == 1 ? lda16(c, ea) : size == 2 ? lda32(c, ea) : lda64(c, ea));
        else switch (size) { case 0: stl8(c, ea, v); break; case 1: stl16(c, ea, v); break; case 2: stl32(c, ea, v); break; default: stl64(c, ea, v); }
        return true;
    }
    if (BITS(27, 3) == 5) {                                     // two registers
        uint32_t kind = BITS(23, 2), each = size == 2 ? 3 : 2, rt2 = BITS(10, 5);
        if (size == 3) return false;
        uint64_t base = XS(c, rn), moved = base + (uint64_t)(sext(BITS(15, 7), 7) * (1 << each)), ea = kind == 1 ? base : moved;
        if (BITS(22, 1)) {
            uint64_t a = load(c, each, ea), b = load(c, each, ea + (1u << each));
            if (size == 1) { a = (uint64_t)(int32_t)a; b = (uint64_t)(int32_t)b; }
            if (kind & 1) set_sp(c, 1, rn, moved);
            set(c, 1, rt, a); set(c, 1, rt2, b);
        } else {
            store(c, each, ea, X(c, rt)); store(c, each, ea + (1u << each), X(c, rt2));
            if (kind & 1) set_sp(c, 1, rn, moved);
        }
        return true;
    }
    if (BITS(27, 3) != 7) return false;
    uint32_t op = BITS(22, 2), kind = 0;
    uint64_t base = XS(c, rn), ea;
    if (size == 3 && op >= 2) return true;                      // prfm
    if (size == 2 && op == 3) return false;
    if (BITS(24, 2) == 1) ea = base + ((uint64_t)BITS(10, 12) << size);
    else if (BITS(21, 1)) {
        if (BITS(10, 2) != 2 || !BITS(14, 1)) return false;
        ea = base + (extended(X(c, BITS(16, 5)), BITS(13, 3)) << (BITS(12, 1) ? size : 0));
    } else {
        kind = BITS(10, 2);
        ea = base + (uint64_t)sext(BITS(12, 9), 9);
        base = ea;
        if (kind == 1) ea = XS(c, rn);
    }
    if (!op) {
        store(c, size, ea, X(c, rt));
        if (kind & 1) set_sp(c, 1, rn, base);
        return true;
    }
    uint64_t v = load(c, size, ea);
    if (op >= 2) v = size == 0 ? (uint64_t)(int8_t)v : size == 1 ? (uint64_t)(int16_t)v : (uint64_t)(int32_t)v;
    if (kind & 1) set_sp(c, 1, rn, base);
    set(c, op != 3, rt, v);
    return true;
}

static bool vector(Cpu *c, uint32_t w) {                        // floating point, vectors and their loads and stores
    for (unsigned m = 0; m < sizeof vector_masks / 4; m++) {
        uint32_t key = w & vector_masks[m];
        for (uint32_t h = (key ^ m * 0x9E3779B9u) * 0x9E3779B1u >> (32 - VECTOR_BITS);; h = (h + 1) & ((1u << VECTOR_BITS) - 1)) {
            if (!vector_forms[h].mask) break;
            if (vector_forms[h].key == key && vector_forms[h].mask == m + 1) { vector_do(c, w, vector_forms[h].what); return true; }
        }
    }
    return false;
}

static bool system_op(Cpu *c, uint32_t w, uint32_t pc) {
    uint32_t rt = BITS(0, 5), reg = BITS(5, 14);                // op1, CRn, CRm, op2
    if (w >> 21 == 0x6A0 && rt == 1) { rt_svc(c, BITS(5, 16), pc); return true; }
    if (w >> 21 == 0x6A1 && !rt) rt_brk(c, BITS(5, 16), pc);
    if (w >> 22 != 0x354) return false;
    uint32_t op0 = BITS(19, 2), in = BITS(21, 1);
#define REG(o1, n, m, o2) ((o1) << 11 | (n) << 7 | (m) << 3 | (o2))
    if (!op0) {
        if (in || rt != 31 || BITS(16, 3) != 3) return false;
        if (BITS(12, 4) == 2) return true;                      // hints
        if (BITS(12, 4) != 3) return false;
        if (BITS(5, 3) == 2) c->excl_addr = ~0ull; else __atomic_thread_fence(__ATOMIC_SEQ_CST);
        return true;
    }
    if (op0 == 1) {                                             // dc zva; the other cache instructions have nothing to do here
        if (!in && reg == REG(3, 7, 4, 1)) memset(c->mem + (uint32_t)(X(c, rt) & ~63ull), 0, 64);
        return true;
    }
    if (op0 != 3) return false;
    if (in) switch (reg) {
        case REG(3, 13, 0, 3): set(c, 1, rt, c->tpidrro); return true;
        case REG(3, 13, 0, 2): set(c, 1, rt, c->tpidr); return true;
        case REG(3, 14, 0, 0): set(c, 1, rt, 19200000); return true;
        case REG(3, 14, 0, 1): case REG(3, 14, 0, 2): set(c, 1, rt, rt_ticks()); return true;
        case REG(3, 4, 2, 0): set(c, 1, rt, c->nzcv); return true;
        case REG(3, 4, 4, 0): set(c, 1, rt, c->fpcr); return true;
        case REG(3, 4, 4, 1): set(c, 1, rt, c->fpsr); return true;
        case REG(3, 0, 0, 7): set(c, 1, rt, 4); return true;
        case REG(3, 0, 0, 1): set(c, 1, rt, 0x8444c004); return true;
    } else switch (reg) {
        case REG(3, 13, 0, 2): c->tpidr = X(c, rt); return true;
        case REG(3, 4, 2, 0): c->nzcv = X(c, rt) & 0xf0000000; return true;
        case REG(3, 4, 4, 0): c->fpcr = X(c, rt) & 0x7c00000; return true;
        case REG(3, 4, 4, 1): c->fpsr = X(c, rt) & 0xf800009f; return true;
    }
    return false;
}

bool interpret_one(Cpu *c, uint32_t w, uint32_t pc) {           // everything but jumps
    switch (BITS(25, 4)) {
    case 8: case 9: return with_number(c, w, pc);
    case 5: case 13: return with_registers(c, w);
    case 4: case 12: return memory(c, w, pc);
    case 6: case 14: return BITS(27, 3) == 3 && !BITS(24, 2) ? memory(c, w, pc) : vector(c, w);
    case 7: case 15: return vector(c, w);
    case 10: case 11: return system_op(c, w, pc);
    }
    return false;
}

static bool in_code(uint64_t a) {
    for (unsigned i = 0; i < sizeof code_at / sizeof *code_at; i++) if (a >= code_at[i].from && a < code_at[i].to) return !(a & 3);
    return false;
}
bool interpret_can(uint64_t a) { return in_code(a) && g_ld32((uint32_t)a); }

// What has run here: for the log, and so that the next build can have it translated
static struct { uint32_t at, from, calls; uint64_t steps; } ran[1024];
static uint32_t nran;
static unsigned note(uint32_t at, uint32_t from) {
    unsigned h = (at >> 2) * 0x9E3779B1u >> 22;
    for (unsigned k = 0; k < 64; k++, h = (h + 1) & 1023) {
        uint32_t was = __atomic_load_n(&ran[h].at, __ATOMIC_RELAXED);
        if (was == at) return h;
        if (was || !os_put_if(&ran[h].at, 0, at)) { if (ran[h].at == at) return h; continue; }
        ran[h].from = from;
        if (os_add(&nran, 1) < 300) printf("interpret: %#x, from %#x\n", (unsigned)at, (unsigned)from);
        return h;
    }
    return 1024;
}
void interpret_report(void) {
    uint64_t steps = 0;
    for (unsigned i = 0; i < 1024; i++) steps += ran[i].steps;
    printf("interpret: %u functions, %llu instructions\n", (unsigned)nran, (unsigned long long)steps);
    for (unsigned i = 0; i < 1024; i++) if (ran[i].steps > 10000)
        printf("interpret: %#x: %u calls, %llu instructions\n", (unsigned)ran[i].at, (unsigned)ran[i].calls, (unsigned long long)ran[i].steps);
}

static bool is_setjmp(uint32_t a) {
    for (unsigned i = 0; i < sizeof setjmps / 4; i++) if (setjmps[i] == a) return true;
    return false;
}

// One function, from c->pc until it returns. What it calls runs the usual way: translated, or again here.
void interpret(Cpu *c) {
    uint32_t pc = (uint32_t)c->pc, first = pc, steps = 0;       // first: jumps to before it, or far past here, may be to another function
    unsigned n = note(pc, (uint32_t)c->x[30]);
    for (;; steps++) {
        uint32_t w = FETCH(pc), to;
        bool jump, call = false;
        uint64_t high = 0;
        if (BITS(26, 5) == 5) { to = pc + (uint32_t)sext(BITS(0, 26), 26) * 4; jump = true; call = w >> 31; }                       // b, bl
        else if (w >> 24 == 0x54 && !BITS(4, 1)) { to = pc + (uint32_t)sext(BITS(5, 19), 19) * 4; jump = holds(c, BITS(0, 4)); }
        else if (BITS(25, 6) == 0x1A) {                                                                                             // cbz, cbnz
            uint64_t v = X(c, BITS(0, 5));
            to = pc + (uint32_t)sext(BITS(5, 19), 19) * 4; jump = (w >> 31 ? v == 0 : (uint32_t)v == 0) != BITS(24, 1);
        } else if (BITS(25, 6) == 0x1B) {                                                                                           // tbz, tbnz
            to = pc + (uint32_t)sext(BITS(5, 14), 14) * 4; jump = (X(c, BITS(0, 5)) >> (w >> 31 << 5 | BITS(19, 5)) & 1) == BITS(24, 1);
        } else if (w >> 25 == 0x6B) {
            uint32_t op = BITS(21, 4);
            if (op == 2) break;                                 // ret
            uint64_t v = X(c, BITS(5, 5));
            if (op > 2) rt_udf(c, pc);
            if (!op && !in_code(v)) { c->pc = v; rt_dispatch(c); break; }          // (nothing to run there: the usual way knows what to say)
            to = (uint32_t)v; jump = true; call = op == 1; high = v & ~0xFFFFFFFFull;
        } else {
            if (!interpret_one(c, w, pc)) { fprintf(stderr, "\ninterpret: %08x at %#x is not known\n", (unsigned)w, (unsigned)pc); rt_udf(c, pc); }
            pc += 4;
            continue;
        }
        if (!jump) { pc += 4; continue; }
        if (call) {
            c->x[30] = pc + 4;
            if (is_setjmp(to)) {
                uint64_t buf = c->x[0];
                if (!setjmp(*(jmp_buf *)rt_setjmp_slot(c, buf))) { rt_setjmp_save(c, buf); c->x[0] = 0; }
                pc = first = (uint32_t)c->x[30]; steps = 0; n = 1024;             // (after longjmp the variables here may be out of date)
                continue;
            }
            c->pc = high | to;
            rt_dispatch(c);
            pc += 4;
            continue;
        }
        if ((w >> 25 == 0x6B || to < first || to > pc + 4096 || BITS(26, 5) == 5) && dispatch_knows(to)) { c->pc = to; rt_dispatch(c); break; }
        if (to < first) first = to;
        pc = to;
    }
    if (n < 1024) { ran[n].calls++; ran[n].steps += steps; }
}
