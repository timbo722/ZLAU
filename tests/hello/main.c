/*
 * ZLAU hello-world. Shows a few facts about the machine it runs on, and saves them to the SD card as
 * zlau_hello.txt. Press HOME to leave.
 * It only checks that the tools work; its one timing is a sanity check, not a performance result.
 * Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <coreinit/core.h>
#include <coreinit/memory.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <whb/log.h>
#include <whb/log_console.h>
#include <whb/proc.h>

static FILE *out;
static int failures;

static void say(const char *fmt, ...) {
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    WHBLogPrint(line);
    if (out) fprintf(out, "%s\n", line);
}

static void check(const char *what, int ok) {
    say("%s  %s", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

/* In the game's memory the lowest byte comes first: a 64-bit load is two 32-bit loads that turn the bytes round */
static inline uint64_t load_le64(const uint8_t *p) {
    uint32_t lo, hi;
    __asm__("lwbrx %0,0,%1" : "=r"(lo) : "r"(p), "m"(*(const uint8_t (*)[8])p));
    __asm__("lwbrx %0,0,%1" : "=r"(hi) : "r"(p + 4), "m"(*(const uint8_t (*)[8])p));
    return (uint64_t)hi << 32 | lo;
}

int main(void) {
    static const uint8_t bytes[8] = {0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11};
    const uint32_t word = 0x01020304;
    uint8_t first;
    memcpy(&first, &word, 1);

    WHBProcInit();
    WHBLogConsoleInit();
    out = fopen("fs:/vol/external01/zlau_hello.txt", "w");

    say("ZLAU hello-world");
    check("32-bit pointers", sizeof(void *) == 4);
    check("big-endian", first == 0x01);
    check("little-endian 64-bit load", load_le64(bytes) == 0x1122334455667788ull);

    uint32_t mem2_addr = 0, mem2_size = 0;
    OSGetMemBound(OS_MEM2, &mem2_addr, &mem2_size);
    say("core %u of %u, CPU %u MHz", (unsigned)OSGetCoreId(), (unsigned)OSGetCoreCount(),
        (unsigned)(OSGetSystemInfo()->coreClockSpeed / 1000000));
    say("MEM2 for this program: %u MiB", (unsigned)(mem2_size >> 20));

    OSTime t0 = OSGetSystemTime();
    OSSleepTicks(OSMillisecondsToTicks(100));
    unsigned ms = (unsigned)OSTicksToMilliseconds(OSGetSystemTime() - t0);
    say("100 ms sleep took %u ms", ms);
    check("clock is sane", ms >= 99 && ms < 200);

    say("RESULT: %s", failures ? "FAILED" : "ALL PASSED");
    say(out ? "Saved to zlau_hello.txt on the SD card." : "Could not write to the SD card.");
    say("Press HOME to leave.");
    if (out) fclose(out);
    out = NULL;

    while (WHBProcIsRunning()) {
        WHBLogConsoleDraw();
        OSSleepTicks(OSMillisecondsToTicks(50));
    }
    WHBLogConsoleFree();
    WHBProcShutdown();
    return 0;
}
