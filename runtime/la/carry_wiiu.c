// Does a thread get all of its registers back when something interrupts it? A loop of the game's went on for ever although its count was right (28 Dec 2026):
// it keeps the carry (a bit of the register XER) from one instruction to another, 40 instructions later. If that bit were lost, the count would never end.
// ZLAU_TEST_CARRY=1: beside the game, a thread of the lowest importance on each core sets the registers, waits a moment and looks at them again.
// ZLAU_TEST_CARRY=seconds (3 and more): instead of the game, for so long with each kind of interruption.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "main_wiiu.h"
#include "os.h"
#include <coreinit/alarm.h>
#include <coreinit/core.h>
#include <coreinit/event.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>

static volatile uint32_t rounds[4], lost[4][3], part;           // lost: XER, CR, the rest
static volatile bool enough;
static volatile struct { uint32_t core, want, got, cr_want, cr_got, part, ms; } first[8];
static volatile uint32_t nfirst;
static int check(int argc, void *argv) {
    (void)argc;
    int core = (int)(intptr_t)argv;
    for (uint32_t n = 0; !enough; n++) {
        uint32_t want = n & 1 ? 0x20000000u : 0, cr = n * 0x9E3779B9u, got, cr_got, a = n, b = ~n;
        double f = (double)n, g = f;
        __asm__ volatile("mtxer %5; mtcr %6; li 0, 300; mtctr 0\n1: addi %2, %2, 1; addi %3, %3, 1; fmr %4, %4; bdnz 1b\n mfxer %0; mfcr %1; li 0, 0; mtxer 0"
                         : "=&r"(got), "=&r"(cr_got), "+&b"(a), "+&b"(b), "+&d"(f) : "r"(want), "r"(cr) : "r0", "ctr", "xer", "cc", "cr2", "cr3", "cr4", "memory");
        if (got != want) lost[core][0]++;
        if (cr_got != cr) lost[core][1]++;
        if (f != g || a != n + 300 || b != ~n + 300) lost[core][2]++;
        if (got != want || cr_got != cr) {
            uint32_t k = os_add(&nfirst, 1);
            if (k < 8) { first[k].core = (uint32_t)core; first[k].want = want; first[k].got = got; first[k].cr_want = cr; first[k].cr_got = cr_got; first[k].part = part; first[k].ms = (uint32_t)OSTicksToMilliseconds(OSGetSystemTime()); }
        }
        rounds[core]++;
    }
    return 0;
}
__asm__(
    ".section .text\n"
    ".global zlau_regs\n"
    "zlau_regs:\n"
    " stwu 1,-448(1)\n"
    " mflr 0\n"
    " stw 0,452(1)\n"
    " stmw 14,16(1)\n"
    " stfd 14,88(1)\n"
    " stfd 15,96(1)\n"
    " stfd 16,104(1)\n"
    " stfd 17,112(1)\n"
    " stfd 18,120(1)\n"
    " stfd 19,128(1)\n"
    " stfd 20,136(1)\n"
    " stfd 21,144(1)\n"
    " stfd 22,152(1)\n"
    " stfd 23,160(1)\n"
    " stfd 24,168(1)\n"
    " stfd 25,176(1)\n"
    " stfd 26,184(1)\n"
    " stfd 27,192(1)\n"
    " stfd 28,200(1)\n"
    " stfd 29,208(1)\n"
    " stfd 30,216(1)\n"
    " stfd 31,224(1)\n"
    " mfcr 0\n"
    " stw 0,8(1)\n"
    " stw 4,12(1)\n"
    " mtxer 5\n"
    " mtcr 5\n"
    " li 0,200\n"
    " mtctr 0\n"
    " lfd 0,0(6)\n"
    " lfd 1,8(6)\n"
    " lfd 2,16(6)\n"
    " lfd 3,24(6)\n"
    " lfd 4,32(6)\n"
    " lfd 5,40(6)\n"
    " lfd 6,48(6)\n"
    " lfd 7,56(6)\n"
    " lfd 8,64(6)\n"
    " lfd 9,72(6)\n"
    " lfd 10,80(6)\n"
    " lfd 11,88(6)\n"
    " lfd 12,96(6)\n"
    " lfd 13,104(6)\n"
    " lfd 14,112(6)\n"
    " lfd 15,120(6)\n"
    " lfd 16,128(6)\n"
    " lfd 17,136(6)\n"
    " lfd 18,144(6)\n"
    " lfd 19,152(6)\n"
    " lfd 20,160(6)\n"
    " lfd 21,168(6)\n"
    " lfd 22,176(6)\n"
    " lfd 23,184(6)\n"
    " lfd 24,192(6)\n"
    " lfd 25,200(6)\n"
    " lfd 26,208(6)\n"
    " lfd 27,216(6)\n"
    " lfd 28,224(6)\n"
    " lfd 29,232(6)\n"
    " lfd 30,240(6)\n"
    " lfd 31,248(6)\n"
    " mr 14,3\n"
    " addi 3,14,3\n"
    " addi 4,14,4\n"
    " addi 5,14,5\n"
    " addi 6,14,6\n"
    " addi 7,14,7\n"
    " addi 8,14,8\n"
    " addi 9,14,9\n"
    " addi 10,14,10\n"
    " addi 11,14,11\n"
    " addi 12,14,12\n"
    " addi 15,14,15\n"
    " addi 16,14,16\n"
    " addi 17,14,17\n"
    " addi 18,14,18\n"
    " addi 19,14,19\n"
    " addi 20,14,20\n"
    " addi 21,14,21\n"
    " addi 22,14,22\n"
    " addi 23,14,23\n"
    " addi 24,14,24\n"
    " addi 25,14,25\n"
    " addi 26,14,26\n"
    " addi 27,14,27\n"
    " addi 28,14,28\n"
    " addi 29,14,29\n"
    " addi 30,14,30\n"
    " addi 31,14,31\n"
    "1:\n"
    " addi 3,3,1\n"
    " addi 8,8,1\n"
    " addi 22,22,1\n"
    " addi 23,23,1\n"
    " fmr 1,1\n"
    " fmr 20,20\n"
    " bdnz 1b\n"
    " mfctr 0\n"
    " stw 0,240(1)\n"
    " mfxer 0\n"
    " stw 0,244(1)\n"
    " mfcr 0\n"
    " stw 0,248(1)\n"
    " lwz 0,12(1)\n"
    " stw 3,252(1)\n"
    " mr 3,0\n"
    " stw 4,16(3)\n"
    " stw 5,20(3)\n"
    " stw 6,24(3)\n"
    " stw 7,28(3)\n"
    " stw 8,32(3)\n"
    " stw 9,36(3)\n"
    " stw 10,40(3)\n"
    " stw 11,44(3)\n"
    " stw 12,48(3)\n"
    " stw 14,56(3)\n"
    " stw 15,60(3)\n"
    " stw 16,64(3)\n"
    " stw 17,68(3)\n"
    " stw 18,72(3)\n"
    " stw 19,76(3)\n"
    " stw 20,80(3)\n"
    " stw 21,84(3)\n"
    " stw 22,88(3)\n"
    " stw 23,92(3)\n"
    " stw 24,96(3)\n"
    " stw 25,100(3)\n"
    " stw 26,104(3)\n"
    " stw 27,108(3)\n"
    " stw 28,112(3)\n"
    " stw 29,116(3)\n"
    " stw 30,120(3)\n"
    " stw 31,124(3)\n"
    " lwz 0,252(1)\n"
    " stw 0,12(3)\n"
    " lwz 0,240(1)\n"
    " stw 0,0(3)\n"
    " lwz 0,244(1)\n"
    " stw 0,4(3)\n"
    " lwz 0,248(1)\n"
    " stw 0,8(3)\n"
    " stfd 0,128(3)\n"
    " stfd 1,136(3)\n"
    " stfd 2,144(3)\n"
    " stfd 3,152(3)\n"
    " stfd 4,160(3)\n"
    " stfd 5,168(3)\n"
    " stfd 6,176(3)\n"
    " stfd 7,184(3)\n"
    " stfd 8,192(3)\n"
    " stfd 9,200(3)\n"
    " stfd 10,208(3)\n"
    " stfd 11,216(3)\n"
    " stfd 12,224(3)\n"
    " stfd 13,232(3)\n"
    " stfd 14,240(3)\n"
    " stfd 15,248(3)\n"
    " stfd 16,256(3)\n"
    " stfd 17,264(3)\n"
    " stfd 18,272(3)\n"
    " stfd 19,280(3)\n"
    " stfd 20,288(3)\n"
    " stfd 21,296(3)\n"
    " stfd 22,304(3)\n"
    " stfd 23,312(3)\n"
    " stfd 24,320(3)\n"
    " stfd 25,328(3)\n"
    " stfd 26,336(3)\n"
    " stfd 27,344(3)\n"
    " stfd 28,352(3)\n"
    " stfd 29,360(3)\n"
    " stfd 30,368(3)\n"
    " stfd 31,376(3)\n"
    " lfd 14,88(1)\n"
    " lfd 15,96(1)\n"
    " lfd 16,104(1)\n"
    " lfd 17,112(1)\n"
    " lfd 18,120(1)\n"
    " lfd 19,128(1)\n"
    " lfd 20,136(1)\n"
    " lfd 21,144(1)\n"
    " lfd 22,152(1)\n"
    " lfd 23,160(1)\n"
    " lfd 24,168(1)\n"
    " lfd 25,176(1)\n"
    " lfd 26,184(1)\n"
    " lfd 27,192(1)\n"
    " lfd 28,200(1)\n"
    " lfd 29,208(1)\n"
    " lfd 30,216(1)\n"
    " lfd 31,224(1)\n"
    " lmw 14,16(1)\n"
    " li 0,0\n"
    " mtxer 0\n"
    " lwz 0,8(1)\n"
    " mtcr 0\n"
    " lwz 0,452(1)\n"
    " mtlr 0\n"
    " addi 1,1,448\n"
    " blr\n");
// base and what every register should be: r3 + n; f: 32 numbers; out: ctr, xer, cr, r3.. (at their numbers), then the 32 numbers
void zlau_regs(uint32_t base, uint32_t *out, uint32_t flags, const double *f);
static volatile uint32_t wrong[4], turns_all[4], nwrong, moves;     // 3: threads that may move from core to core, as many of the game's do (kthread.c)
static volatile struct { uint32_t core, reg, want, got, part, ms; } bad_reg[16];
static void blame(int core, uint32_t reg, uint32_t want, uint32_t got) {
    uint32_t k = os_add(&nwrong, 1);
    wrong[core]++;
    if (k < 16) { bad_reg[k].core = (uint32_t)core; bad_reg[k].reg = reg; bad_reg[k].want = want; bad_reg[k].got = got; bad_reg[k].part = part; bad_reg[k].ms = (uint32_t)OSTicksToMilliseconds(OSGetSystemTime()); }
}
static int check_all(int argc, void *argv) {
    (void)argc;
    int core = (int)(intptr_t)argv;
    union { double d[32]; uint32_t u[64]; } f; uint32_t out[32 + 64] __attribute__((aligned(8)));
    for (uint32_t n = 1; !enough; n++) {
        uint32_t base = n * 0x9E3779B9u, flags = (base & 0x5FFFFF80u) & 0x20000000u;
        for (int k = 0; k < 32; k++) f.d[k] = (double)(int32_t)(base + (uint32_t)k * 77777u);
        flags |= n & 1 ? 0x20000000u : 0;
        const uint32_t from = OSGetCoreId();
        zlau_regs(base, out, flags, f.d);
        if (OSGetCoreId() != from) os_add(&moves, 1);
        if (out[0]) blame(core, 100, 0, out[0]);
        if (out[1] != flags) blame(core, 101, flags, out[1]);
        if (out[2] != flags) blame(core, 102, flags, out[2]);
        for (uint32_t k = 3; k < 32; k++) {
            uint32_t want = k == 13 ? out[13] : k == 14 ? base : base + k + (k == 3 || k == 8 || k == 22 || k == 23 ? 200 : 0);
            if (out[k] != want) blame(core, k, want, out[k]);
        }
        for (int k = 0; k < 64; k++) if (out[32 + k] != f.u[k]) blame(core, 200 + (uint32_t)k / 2, f.u[k], out[32 + k]);
        turns_all[core]++;
    }
    return 0;
}
static void say_all(void) {
    printf("carry: all registers: %u %u %u times, wrong %u %u %u\n", (unsigned)turns_all[0], (unsigned)turns_all[1], (unsigned)turns_all[2], (unsigned)wrong[0], (unsigned)wrong[1], (unsigned)wrong[2]);
    printf("carry: moving threads: %u times, moved in the middle %u times, wrong %u; the short check %u times, wrong %u %u %u\n", (unsigned)turns_all[3], (unsigned)moves, (unsigned)wrong[3], (unsigned)rounds[3],
           (unsigned)lost[3][0], (unsigned)lost[3][1], (unsigned)lost[3][2]);
    static uint32_t told;
    for (; told < nwrong && told < 16; told++) printf("carry: core %u register %u (100 ctr, 101 xer, 102 cr, 200 f0): %08x became %08x, part %u at %u ms\n", (unsigned)bad_reg[told].core, (unsigned)bad_reg[told].reg,
        (unsigned)bad_reg[told].want, (unsigned)bad_reg[told].got, (unsigned)bad_reg[told].part, (unsigned)bad_reg[told].ms);
}
static volatile double fsums[3];
static void floats(int core) { double x = (double)OSGetTick(); for (int k = 0; k < 20; k++) x = x * 1.0000001 + 0.5; fsums[core] += x; }
static OSThread *start(int (*f)(int, void *), int arg, int priority, int core) {
    OSThread *t = memalign(16, sizeof *t); uint8_t *s = memalign(16, 16384);
    if (!t || !s || !OSCreateThread(t, (OSThreadEntryPointFn)f, arg, (char *)(intptr_t)arg, s + 16384, 16384, priority, (OSThreadAttributes)(core == 3 ? 7 : 1 << core))) return NULL;
    OSResumeThread(t);
    return t;
}
static int mover(int argc, void *argv) {                        // part 6 (beside the game: at once)
    while (part && part < 6 && !enough) OSSleepTicks(OSMillisecondsToTicks(20));
    return argc & 1 ? check(argc, (void *)3) : check_all(argc, (void *)3);
}
static void say(const char *name) {
    printf("carry: %s: looked %u %u %u times, wrong XER %u %u %u, wrong CR %u %u %u, wrong others %u %u %u\n", name, (unsigned)rounds[0], (unsigned)rounds[1], (unsigned)rounds[2], (unsigned)lost[0][0], (unsigned)lost[1][0],
           (unsigned)lost[2][0], (unsigned)lost[0][1], (unsigned)lost[1][1], (unsigned)lost[2][1], (unsigned)lost[0][2], (unsigned)lost[1][2], (unsigned)lost[2][2]);
    static uint32_t told;
    for (; told < nfirst && told < 8; told++)
        printf("carry: core %u, part %u, at %u ms: XER %08x became %08x, CR %08x became %08x\n", (unsigned)first[told].core, (unsigned)first[told].part, (unsigned)first[told].ms, (unsigned)first[told].want, (unsigned)first[told].got,
               (unsigned)first[told].cr_want, (unsigned)first[told].cr_got);
}
static int beside(int argc, void *argv) {
    (void)argc; (void)argv;
    while (!enough) { OSSleepTicks(OSSecondsToTicks(5)); say("beside the game"); say_all(); }
    return 0;
}
void carry_beside(void) {
    if (!getenv("ZLAU_TEST_CARRY") || atoi(getenv("ZLAU_TEST_CARRY")) != 1) return;
    for (int k = 0; k < 3; k++) { start(check, k, 31, k); start(check_all, k, 31, k); start(mover, k, 31, 3); }
    start(beside, 0, 8, 2);
}

// ---- instead of the game: one kind of interruption after the other
static OSEvent event[3];
static OSAlarm alarm[3];
static volatile uint32_t sums[3];
static uint32_t carries(uint32_t n) { uint64_t s = n; for (int k = 0; k < 50; k++) s = s * 0x100000001B3ull - (s >> 7); return (uint32_t)(s >> 32); }     // work that changes the carry
static void rings(OSAlarm *a, OSContext *c) { (void)a; (void)c; sums[OSGetCoreId()] += carries((uint32_t)OSGetTick()); }
static int sleeper(int argc, void *argv) {                      // part 2: wakes up on its own; 3: another core wakes it up; 5: equally important and always busy
    (void)argc;
    int core = (int)(intptr_t)argv;
    while (!enough) {
        if (part == 2 || part == 6) OSSleepTicks(OSMicrosecondsToTicks(200));
        else if (part == 3) { OSSignalEvent(&event[(core + 1) % 3]); OSWaitEventWithTimeout(&event[core], OSMicrosecondsToTicks(300)); }
        else OSSleepTicks(OSMillisecondsToTicks(50));
        sums[core] += carries((uint32_t)OSGetTick());
        floats(core);
    }
    return 0;
}
static int busy(int argc, void *argv) {
    (void)argc;
    int core = (int)(intptr_t)argv;
    while (!enough) { if (part == 5) { sums[core] += carries((uint32_t)OSGetTick()); floats(core); } else OSSleepTicks(OSMillisecondsToTicks(20)); }
    return 0;
}
static int director(int argc, void *argv) {
    (void)argc;
    int seconds = (int)(intptr_t)argv;
    static const char *const name[] = { "", "alone", "threads that sleep 0.2 ms", "threads woken by the next core", "alarms every 0.1 ms", "a busy thread as important as it", "threads that move between the cores" };
    for (part = 1; part <= 6; part++) {
        for (int t = 0; t < seconds; t++) { OSSleepTicks(OSSecondsToTicks(1)); }
        say(name[part]); say_all();
    }
    printf("carry: all done\n");
    enough = true;
    OSSleepTicks(OSMillisecondsToTicks(300));
    wiiu_ended(0);
    return 0;
}
static int alarms(int argc, void *argv) {                       // (an alarm rings on the core that set it)
    (void)argc;
    int core = (int)(intptr_t)argv;
    while (part < 4 && !enough) OSSleepTicks(OSMillisecondsToTicks(10));
    OSCreateAlarm(&alarm[core]);
    OSSetPeriodicAlarm(&alarm[core], OSGetSystemTime(), OSMicrosecondsToTicks(100), rings);
    while (part == 4 && !enough) OSSleepTicks(OSMillisecondsToTicks(10));
    OSCancelAlarm(&alarm[core]);
    return 0;
}
bool carry_test(void) {
    int seconds = getenv("ZLAU_TEST_CARRY") ? atoi(getenv("ZLAU_TEST_CARRY")) : 0;
    if (seconds < 3) return false;
    part = 1;
    for (int k = 0; k < 3; k++) { OSInitEvent(&event[k], FALSE, OS_EVENT_MODE_AUTO); start(check, k, 20, k); start(check_all, k, 20, k); start(sleeper, k, 12, k); start(busy, k, 20, k); start(alarms, k, 13, k); }
    for (int k = 0; k < 6; k++) start(mover, k, 20, 3);
    start(director, seconds, 8, 1);
    return true;
}
