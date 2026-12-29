// The game's own instructions, one by one, for functions that were not translated (interpret.c).
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#ifndef INTERPRET_H
#define INTERPRET_H
#include "cpu.h"
#include <stdbool.h>
bool interpret_can(uint64_t addr);                              // is this an address in the game's code?
void interpret(Cpu *c);                                         // the function at c->pc
bool interpret_one(Cpu *c, uint32_t word, uint32_t pc);         // one instruction that isn't a jump; false: not known
void interpret_report(void);
bool dispatch_knows(uint32_t addr);                             // (dispatch.c) translated, or replaced by a function of ours
#endif
