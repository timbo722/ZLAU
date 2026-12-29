// Compares runtime/la/sqrt_wiiu.c with the C library for every float mantissa and both kinds of exponent, also with the worst estimate
// the processor may give. Under Ubuntu:
//   powerpc-linux-gnu-gcc -mcpu=750 -mhard-float -O2 -ffp-contract=off -static tests/sqrt.c -lm -o sqrt && qemu-ppc -cpu 750 ./sqrt 0      (also + and -)
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include <math.h>
#include <stdio.h>
static double worse = 1.0;
#define WORSE(y) ((y) * worse)
#include "../runtime/la/sqrt_wiiu.c"
float __real___ieee754_sqrtf(float x) { return (float)sqrt((double)x); }
int main(int n, char **v) {
    worse = n < 2 || v[1][0] == '0' ? 1.0 : v[1][0] == '+' ? 1.0 + 1.0 / 4096 : 1.0 - 1.0 / 4096;
    unsigned long bad = 0, all = 0;
    for (uint32_t u = 0x3F800000u; u < 0x40800000u; u++, all++) {
        union { uint32_t u; float f; } a = { u }, r = { .f = __wrap___ieee754_sqrtf(a.f) }, s = { .f = (float)sqrt((double)a.f) };
        if (r.u != s.u && bad++ < 3) printf("%08x: %08x, should be %08x\n", (unsigned)u, (unsigned)r.u, (unsigned)s.u);
    }
    printf("sqrt %s: %lu compared, %lu different\n", n > 1 ? v[1] : "0", all, bad);
    return bad != 0;
}
