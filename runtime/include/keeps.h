// A test: does every function of the game put x19 to x29 and the stack pointer back before it returns, as the rules for ARM64 code say?
// Only for a separate test build, whose game code says FN_KEEPS instead of FN_ENTER; keeps_wiiu.c has the other half.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
typedef struct { void *cpu; unsigned at; unsigned long long x[11], sp; } Keeps;
void keeps_begin(Keeps *k, void *cpu, unsigned at);
void keeps_end(Keeps *k);
void keeps_report(void);
#define FN_KEEPS(a) __attribute__((cleanup(keeps_end))) Keeps keeps_; keeps_begin(&keeps_, c, (unsigned)(a))
