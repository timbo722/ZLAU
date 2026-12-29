// The names ZLAA's services use for the translated program's state, given in terms of cpu.h.
// In the game's memory the lowest byte of a number comes first, on every machine: always go through these, never through a plain pointer.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#ifndef RECOMP_RUNTIME_H
#define RECOMP_RUNTIME_H
#include <stdlib.h>
#include "cpu.h"
#include "rt.h"
#include "os.h"

typedef Cpu CPU;
typedef GuestFn RecompFunc;

#define LA_ACCESS(bits) \
    static inline uint64_t ld##bits(CPU *c, uint64_t a) { return le_ld##bits(c->mem + (uint32_t)a); } \
    static inline void st##bits(CPU *c, uint64_t a, uint64_t v) { le_st##bits(c->mem + (uint32_t)a, (uint##bits##_t)v); }
LA_ACCESS(8) LA_ACCESS(16) LA_ACCESS(32) LA_ACCESS(64)

static inline void recomp_call_addr(CPU *c, uint64_t addr) { c->pc = addr; rt_dispatch(c); }
static inline uint64_t recomp_cntpct(void) { return rt_ticks(); }

// dispatch.c
void dispatch_register(const GameLibModule *part);      // before the first call
RecompFunc recomp_lookup(uint64_t addr);                // the translated function at addr (not replacements), or NULL
extern RecompFunc (*recomp_override)(uint64_t addr);    // asked first: a replacement for the function at addr, or NULL
void dispatch_forget(uint64_t addr);                    // the function at addr was replaced
uint32_t dispatch_function_at(uint32_t pc);             // start of the translated function holding pc (for reports)

#define exit(code) os_exit(code)
#endif
