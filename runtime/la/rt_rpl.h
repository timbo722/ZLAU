// The table of functions the main program gives the helper library (zlau_rt.rpl) on the Wii U.
// Libraries can't use functions of the main program, so the helper library passes these calls on.
// The arrangement is not ZLAU's own design: see CREDITS.md.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
#include "cpu.h"
#include "rt.h"
typedef struct {
    void (*dispatch_miss)(Cpu *c);
    void (*svc)(Cpu *c, uint32_t imm, uint64_t pc);
    void (*udf)(Cpu *c, uint64_t pc);
    void (*brk)(Cpu *c, uint32_t imm, uint64_t pc);
    uint64_t (*ticks)(void);
    int (*hook)(Cpu *c, uint64_t site);
    void *(*setjmp_slot)(Cpu *c, uint64_t buf);
    void (*setjmp_save)(Cpu *c, uint64_t buf);
    void (*atomic_lock)(uint32_t bucket);
    void (*atomic_unlock)(uint32_t bucket);
    void (*oob_log)(uint32_t kind, uint32_t ea, uint64_t pc, uint64_t lr);
    uint32_t arena_size;
} RtHooks;
void zlau_rt_set_hooks(const RtHooks *h);
