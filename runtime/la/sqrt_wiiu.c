// The square root of a float. The Wii U's processor can't do it in one step, and the C library does it bit by bit. This starts from
// the processor's estimate of 1/sqrt(x) (right to 1 part in 4,096) and improves it. Every result is the same as the C library's:
// tests/sqrt.c compares them all. Put in place of __ieee754_sqrtf with ld's --wrap.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include <stdint.h>
#ifndef WORSE
#define WORSE(y) (y)
#endif
float __real___ieee754_sqrtf(float x);
float __wrap___ieee754_sqrtf(float x) {
    union { float f; uint32_t u; } a = { x };
    if (a.u - 0x00800000u >= 0x7F000000u) return __real___ieee754_sqrtf(x);        // 0, very small, negative, infinite, not a number
    double d = x, y, s;
    __asm__("frsqrte %0,%1" : "=d"(y) : "d"(d));
    y = WORSE(y);
    double h = 0.5 * d;
    y = y * (1.5 - h * y * y);
    y = y * (1.5 - h * y * y);
    s = d * y;
    s = s + 0.5 * y * (d - s * s);
    return (float)s;
}
