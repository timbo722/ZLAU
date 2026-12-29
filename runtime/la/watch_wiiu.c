// When something goes wrong on the console, say what: on the TV and in results/<test>_stuck.txt. See main_wiiu.h.
// One thread per core that comes before all of the game's. If the frames, the main program or a core stand still, or a thread
// crashed, whichever core still works makes the report.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "main_wiiu.h"
#include "kernel.h"
#include "nvn/commands.h"
#include "nvn/nvn.h"
#include "os.h"
#include "timing.h"
#include <coreinit/context.h>
#include <coreinit/core.h>
#include <coreinit/dynload.h>
#include <coreinit/exception.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/memexpheap.h>
#include <coreinit/memorymap.h>
#include <coreinit/screen.h>
#include <coreinit/spinlock.h>
#include <coreinit/launch.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <whb/log.h>
#include <whb/log_console.h>

#define MAIN_LIMIT 45                                           // seconds without a sign of life
#define CORE_LIMIT 8                                            // a core that doesn't even let its watcher run (that comes before all of the game's): soon, before more stands still
#define LOADING_LIMIT 150
#define FRAME_LIMIT 60

// ---- crashes: the thread is sent to park(), so the rest goes on and can tell about it
static struct { OSContext c; const char *what; OSThread *t; } crash;
static volatile uint32_t crashes;
#define KEPT 8
static struct { OSContext c; const char *what; OSThread *t; OSTime at; volatile uint32_t full; } kept[KEPT];   // the first few, for normal play: see watch_tell_crashes
static uint8_t park_stack[16][2048] __attribute__((aligned(16)));
// Each has its own stack, and stops instead of sleeping: a sleeping thread's timer is on its stack, and two on one stack
// would break the console's list of timers.
static void park(void) { for (;;) OSSuspendThread(OSGetCurrentThread()); }
static BOOL crashed(OSContext *c, const char *what) {
    if (!crashes) { crash.c = *c; crash.what = what; crash.t = OSGetCurrentThread(); }
    uint32_t n = os_add(&crashes, 1);
    if (n < KEPT) { kept[n].c = *c; kept[n].what = what; kept[n].t = OSGetCurrentThread(); kept[n].at = OSGetSystemTime(); __asm__ volatile("eieio"); kept[n].full = 1; }
    c->srr0 = (uint32_t)park;
    c->gpr[1] = (uint32_t)park_stack[n & 15] + sizeof park_stack[0] - 64;
    return TRUE;
}
static BOOL on_dsi(OSContext *c) { return crashed(c, "bad memory access"); }
static BOOL on_isi(OSContext *c) { return crashed(c, "bad jump"); }
static BOOL on_program(OSContext *c) { return crashed(c, "bad instruction"); }
static BOOL on_alignment(OSContext *c) { return crashed(c, "misaligned access"); }
static BOOL on_machine(OSContext *c) { return crashed(c, "machine check"); }
static BOOL on_float(OSContext *c) { return crashed(c, "floating-point error"); }

// From a loop of the game's that once didn't stop (tools/m5/counts.py): its count became impossible, and it ends now, before it writes anything wrong
void loop_ran_on(uint32_t at, uint32_t left, uint32_t began, uint32_t from, uint32_t to) {
    static volatile uint32_t told;
    OSThread *t = OSGetCurrentThread();
    if (os_add(&told, 1) < 20) printf("LOOP %x RAN ON: %#x rounds left, the count in memory is %#x, reads at %#x, writes at %#x; thread %s, core %u, allowed %u\n", (unsigned)at, (unsigned)left, (unsigned)began,
                                      (unsigned)from, (unsigned)to, OSGetThreadName(t) ? OSGetThreadName(t) : "?", (unsigned)OSGetCoreId(), (unsigned)(t->attr & 7));
}
static int faulty(int kind, void *arg) {
    if (arg) {                                                  // (Cemu can't catch crashes: only what happens after one)
        OSContext c = { .srr0 = 0x1234 };
        crashed(&c, "pretended");
        __asm__ volatile("mr 1,%0; mtctr %1; bctr" : : "b"(c.gpr[1]), "b"(c.srr0) : "ctr");
    }
    static uint8_t bytes[16] __attribute__((aligned(8)));
    if (kind) { uint32_t v; __asm__ volatile("lwz %0,4(%1)" : "=r"(v) : "b"(0) : "memory"); (void)v; }
    else { float f; __asm__ volatile("lfs %0,1(%1)" : "=f"(f) : "b"(bytes) : "memory"); (void)f; }
    return 0;
}
// Make two mistakes on purpose, once per start. If the console hangs on it, the next start leaves it out.
static void try_crashes(bool pretend) {
    static const char *const name[] = { "misaligned float", "bad address" };
    static OSThread t[2];
    static uint8_t stack[2][8192] __attribute__((aligned(16)));
    const char *file = ZLAU_SD "/crashtest.txt";
    char was = 0;
    int fd = open(file, O_RDONLY);
    if (fd >= 0) { if (read(fd, &was, 1) != 1) was = 0; close(fd); }
    if (was == 'T') { printf("crash test: hung last time, left out\n"); return; }
    if ((fd = open(file, O_CREAT | O_TRUNC | O_WRONLY, 0666)) >= 0) { write(fd, "T", 1); close(fd); }
    uint32_t before;
    for (int k = 0; k < 2; k++) {
        before = crashes;
        OSCreateThread(&t[k], faulty, k, pretend ? t : NULL, stack[k] + sizeof stack[k], sizeof stack[k], 10, OS_THREAD_ATTRIB_AFFINITY_CPU2);
        OSResumeThread(&t[k]);
        OSSleepTicks(OSMillisecondsToTicks(200));
        printf("crash test: %s: %s\n", name[k], crashes != before ? "caught" : "no error");
    }
    if (atoi(getenv("ZLAU_CRASH_TEST")) != 3) { crashes = 0; memset(kept, 0, sizeof kept); }    // (3: leave them for watch_tell_crashes)
    if ((fd = open(file, O_CREAT | O_TRUNC | O_WRONLY, 0666)) >= 0) { write(fd, "K", 1); close(fd); }
}

// ---- the report
static volatile uint32_t main_beat, beats[3];
static volatile bool main_away, done;
static struct { uint32_t pc, lr, sp; OSThread *t; } last[3];     // what each core's watcher interrupted
static OsMutex screen = OS_MUTEX_INIT;
static char report[64000], file_name[128];
static uint32_t report_size;
static volatile int saved;
static volatile uint32_t claimed;                                // (one report is enough)
static volatile bool all_saved;
static unsigned last_frame;
static bool looking;                                            // ZLAU_LOOK=frame,frame: what every thread is doing then, to the log
static uint32_t now_s(void) { return (uint32_t)OSTicksToSeconds(OSGetSystemTime()); }

__attribute__((format(printf, 1, 2))) static void say(const char *format, ...) {
    va_list a;
    va_start(a, format);
    if (looking) { vprintf(format, a); va_end(a); return; }
    int n = vsnprintf(report + report_size, sizeof report - report_size, format, a);
    va_end(a);
    if (n > 0) report_size += (uint32_t)n < sizeof report - report_size ? (uint32_t)n : sizeof report - report_size - 1;
}
static bool valid(uint32_t a) {                                  // (Cemu's own answer is always no: there, the program's memory)
    static uint32_t here;
    return OSIsAddressValid((uint32_t)&here) ? OSIsAddressValid(a) : a >= 0x10000000 && a < 0x50000000;
}
static void calls(uint32_t sp) {                                 // (only addresses in main memory are followed)
    for (int k = 0; k < 10 && sp >= 0x10000000 && !(sp & 3) && valid(sp); k++) {
        uint32_t up = *(uint32_t *)sp;
        if (up <= sp || (up & 3) || !valid(up + 4)) break;
        say(" %07x", (unsigned)*(uint32_t *)(up + 4));
        sp = up;
    }
    say("\n");
}
static void one_thread(OSThread *t, const char *name) {
    const OSContext *c = &t->context;
    say("%s: state %d, prio %d, cores %d, pc %07x lr %07x%s%s calls", name, t->state, (int)t->priority, t->attr & 7, (unsigned)c->srr0, (unsigned)c->lr,
        t->suspendCounter ? " suspended" : "", t->mutex ? " in mutex" : "");
    if (t->mutex) say(" (owner %s)", t->mutex->owner ? os_host_name(t->mutex->owner) : "-");
    calls(c->gpr[1]);
}
// In normal play nobody makes the report, and a crash would look like a game that just stopped: so every crash goes to the log. Called by the saver, often.
void watch_tell_crashes(void) {
    static uint32_t told;
    while (told < KEPT && kept[told].full) {
        const OSContext *c = &kept[told].c;
        printf("CRASH %u: %s, in %s, %u ms ago, frame %u: pc %07x address %08x dsisr %08x lr %07x sp %08x\nCRASH %u registers:", (unsigned)told + 1, kept[told].what, os_host_name(kept[told].t),
               (unsigned)OSTicksToMilliseconds(OSGetSystemTime() - kept[told].at), (unsigned)nvn_frame_count(), (unsigned)c->srr0, (unsigned)c->dar, (unsigned)c->dsisr, (unsigned)c->lr, (unsigned)c->gpr[1], (unsigned)told + 1);
        for (int k = 0; k < 32; k++) printf(" %08x", (unsigned)c->gpr[k]);
        printf("\nCRASH %u calls", (unsigned)told + 1);
        uint32_t sp = c->gpr[1];
        for (int k = 0; k < 24 && sp >= 0x10000000 && !(sp & 3) && valid(sp); k++) {
            uint32_t up = *(uint32_t *)sp;
            if (up <= sp || (up & 3) || !valid(up + 4)) break;
            printf(" %07x", (unsigned)*(uint32_t *)(up + 4));
            sp = up;
        }
        printf("\n");
        told++;
    }
}
// A thread that runs right now: what the console noted of it is old. But its stack is there: every row of calls that can be found on it, the deepest first.
// (Rows of calls that ended are among them, as far as nothing has been written over them.)
static void rows_of_calls(uint32_t low, uint32_t high, const char *name);
static void live_calls(OSThread *t, const char *name) {
    if (t->state == OS_THREAD_STATE_RUNNING) rows_of_calls((uint32_t)t->stackEnd, (uint32_t)t->stackStart, name);
}
// The console's own stack of each core, where it handles interrupts and goes from thread to thread: in coreinit's data, one after the other (found from the
// report of test 98). What is on core 0's when it has stopped, and for comparison the others'.
static uint32_t coreinit_data(void) {
    static OSDynLoad_NotifyData info[64];
    int n = OSDynLoad_GetNumberOfRPLs();
    uint32_t base = 0;
    if (n > 0 && OSDynLoad_GetRPLInfo(0, (uint32_t)(n > 64 ? 64 : n), info))
        for (int k = 0; k < n && k < 64; k++) if (info[k].name && valid((uint32_t)info[k].name) && strstr(info[k].name, "coreinit")) base = info[k].dataAddr;
    return base;
}
static void system_stacks(void) {
    uint32_t base = coreinit_data();
    if (!base || !valid(base + 0x14000) || !valid(base + 0x20000)) { say("(the console's own stacks: not found)\n"); return; }
    static const char *const names[3] = { "the console itself, core 0", "the console itself, core 1", "the console itself, core 2" };
    for (uint32_t c = 0; c < 3; c++) {
        uint32_t low = base + 0x14000 + c * 0x4000, high = low + 0x4000;
        rows_of_calls(low, high, names[c]);
        say("the words at its end, from %08x:", (unsigned)high - 0x600);
        for (uint32_t a = high - 0x600, blank = 0; a < high; a += 4) {      // (rows of nothing left out)
            const volatile uint32_t *w = (const volatile uint32_t *)a;
            if (!(a & 31)) { blank = !(w[0] | w[1] | w[2] | w[3] | w[4] | w[5] | w[6] | w[7]); if (!blank) say("\n %05x:", (unsigned)(a - base)); }
            if (!blank) say(" %x", (unsigned)*w);
        }
        say("\n");
    }
}
static void rows_of_calls(uint32_t low, uint32_t high, const char *name) {
    uint32_t seen[64], nseen = 0;
    if (!valid(low) || !valid(high - 4) || high <= low || high - low > 4u << 20) return;
    say("on the stack of %s (%08x to %08x):\n", name, (unsigned)low, (unsigned)high);
    int rows = 0;
    for (uint32_t a = (low + 7) & ~7u; a < high - 8 && rows < 24; a += 8) {
        uint32_t sp = a, steps = 0;
        bool known = false;
        for (uint32_t up; (up = *(volatile uint32_t *)sp) > sp && up < high - 4 && !(up & 7) && steps < 40; sp = up, steps++)
            for (uint32_t k = 0; k < nseen; k++) known |= seen[k] == up && !steps;
        if (steps < 3 || known) continue;
        say(" %08x:", (unsigned)a);
        sp = a;
        for (uint32_t k = 0; k < steps && k < 14; k++) { sp = *(volatile uint32_t *)sp; say(" %07x", (unsigned)*(volatile uint32_t *)(sp + 4)); if (nseen < 64) seen[nseen++] = sp; }
        say("\n");
        rows++;
    }
}
// Which of the console's own locks and lists name a thread? Looked for in the data of its libraries (coreinit first).
static OSThread *named[200];
static uint32_t nnamed;
static void who(uint32_t from, uint32_t size, const char *library) {
    for (uint32_t a = from, told = 0; a < from + size && told < 60; a += 4) {
        if (!(a & 0xFFF) && !valid(a)) { a += 0xFFC; continue; }
        uint32_t v = *(volatile uint32_t *)a;
        if (v < 0x10000000 || v >= 0x50000000) continue;
        for (uint32_t k = 0; k < nnamed; k++) {
            if ((uint32_t)named[k] != v) continue;
            const uint32_t *w = (const uint32_t *)a;
            say(" %s+%05x: %.20s; %08x %08x %08x\n", library, (unsigned)(a - from), named[k]->name && valid((uint32_t)named[k]->name) ? named[k]->name : "-", (unsigned)w[1], (unsigned)w[2], (unsigned)w[3]);
            told++;
        }
    }
}
static void locks(void) {
    OSThread *t = OSGetCurrentThread();
    for (int k = 0; k < 200 && t->activeLink.prev && valid((uint32_t)t->activeLink.prev); k++) t = t->activeLink.prev;
    for (nnamed = 0; t && valid((uint32_t)t) && nnamed < 200; t = t->activeLink.next) named[nnamed++] = t;
    int n = OSDynLoad_GetNumberOfRPLs();
    say("\nthreads named in the console's libraries (%d), and the three words behind:\n", n);
    static OSDynLoad_NotifyData info[64];
    if (n > 64) n = 64;
    if (n > 0 && OSDynLoad_GetRPLInfo(0, (uint32_t)n, info))
        for (int k = 0; k < n; k++) {
            const char *name = info[k].name && valid((uint32_t)info[k].name) ? info[k].name : "?", *slash = strrchr(name, '\\');
            if (slash) name = slash + 1;
            if (strstr(name, "coreinit") && valid(info[k].dataAddr)) who(info[k].dataAddr, info[k].dataSize, "coreinit");
        }
    else { uint32_t near = (uint32_t)&MEMAllocFromDefaultHeapEx & ~0xFFFu; say(" (from %08x)\n", (unsigned)near - 0x20000); who(near - 0x20000, 0x60000, "near"); }
}
static void running_thread(OSThread *t, const char *name) { if (t->state == OS_THREAD_STATE_RUNNING) one_thread(t, name); }
static int save(int argc, void *arg) {
    (void)argc; (void)arg;
    int fd = open(file_name, O_CREAT | O_TRUNC | O_WRONLY, 0666);
    if (fd < 0) { saved = -1; return 0; }
    bool ok = write(fd, report, report_size) == (ssize_t)report_size;
    fsync(fd);
    saved = close(fd) == 0 && ok ? 1 : -1;
    if (holding()) hold_write();                                // (the pictures and the log of this run: after the report, they are less important)
    all_saved = true;
    return 0;
}
// The game has the screen, and nothing will come of it any more: take it, without the graphics chip. The two pictures go where the fast memory begins
// (the chip's targets were there).
static bool taken;
static void take_screen(void) {
    static uint32_t size[2];
    if (!taken) {
        OSScreenInit();
        size[0] = OSScreenGetBufferSizeEx(SCREEN_TV); size[1] = OSScreenGetBufferSizeEx(SCREEN_DRC);
        OSScreenSetBufferEx(SCREEN_TV, (void *)0xF4000000);
        OSScreenSetBufferEx(SCREEN_DRC, (void *)(0xF4000000 + ((size[0] + 0xFFF) & ~0xFFFu)));
        taken = true;
    }
}
static void show_taken(const char **at) {
    for (int twice = 0; twice < 2; twice++) {                    // (two pictures, shown in turns)
        const char *p = *at;
        for (int s = 0; s < 2; s++) OSScreenClearBufferEx((OSScreenID)s, 0x20304000);
        for (int k = 0; k < 15; k++) {
            char text[70];
            size_t n = strcspn(p, "\n");
            if (k == 0) snprintf(text, sizeof text, "STUCK. Please take a photo. %s", saved > 0 ? "Saved on the SD card." : saved ? "SAVING FAILED." : "Not saved.");
            else if (k < 3) { size_t w = strcspn(report, "\n"), from = (size_t)(k - 1) * 62; snprintf(text, sizeof text, "%.*s", (int)(w > from ? w - from > 62 ? 62 : w - from : 0), report + (from < w ? from : 0)); }     // why: on every page
            else if (k == 14) snprintf(text, sizeof text, "Then hold the power button until it is off.");
            else { snprintf(text, sizeof text, "%.*s", (int)(n > 62 ? 62 : n), p); p += n > 62 ? 62 : n; if (*p == '\n') p++; }
            for (int s = 0; s < 2; s++) OSScreenPutFontEx((OSScreenID)s, 0, (uint32_t)k, text);
        }
        for (int s = 0; s < 2; s++) OSScreenFlipBuffersEx((OSScreenID)s);
        if (!twice) for (int s = 0; s < 2; s++) OSScreenEnableEx((OSScreenID)s, TRUE);
        if (twice) *at = p;
    }
}
static void show(void) {                                         // 12 lines at a time
    static const char *at = report;
    if (!screen_ours()) { if (!*at) at = report; if (taken) show_taken(&at); return; }
    WHBLogPrintf("--- STUCK. Please take a photo. %s", saved > 0 ? "Saved on the SD card." : saved ? "SAVING FAILED." : "Not saved yet.");
    if (!*at) at = report;
    for (int k = 0; k < 13 && *at; k++) {                       // (the GamePad shows about 58 letters of a line)
        char text[60];
        size_t n = strcspn(at, "\n");
        if (n > 58) n = 58;
        snprintf(text, sizeof text, "%.*s", (int)n, at);
        WHBLogPrint(text);
        at += n + (at[n] == '\n');
    }
    WHBLogConsoleDraw();
}
void ipc_now(char *s, size_t size);                     // ipc.c
static void everyone(void);
static void who_holds(void);
void gpu_state_text(char *s, size_t size);              // nvn/gpu_wiiu.c
static void make_report(const char *why, uint32_t frame) {
    say("why: %s; frame %u; main program last seen %u s ago%s; saver %u s ago, %s\n", why, (unsigned)frame, (unsigned)(now_s() - main_beat),
        main_away ? " (HOME)" : "", (unsigned)(now_s() - saver_beat), saver_step);
    char text[128];
    timing_summary(text, sizeof text);
    extern OSMutex malloc_lock;
    say("saver: %s\n", saver_step);
    char drawing[160];
    gpu_state_text(drawing, sizeof drawing);
    if (nvn_drawing) say("%s\n", drawing);
    say("%s\nmalloc: %s; edges %s\n", text, malloc_lock.owner ? os_host_name(malloc_lock.owner) : "free", gmem_edges_ok() ? "whole" : "OVERWRITTEN");
    for (int k = 0; k < 3; k++) say("core %d: seen %u s ago\n", k, (unsigned)(now_s() - beats[k]));
    if (!main_away) show();                                     // the rest may fail: this much is on the TV by then
    if (crashes) {
        say("crash: %s, %u in all, in %s: pc %07x address %08x dsisr %08x lr %07x sp %08x\nregisters:", crash.what, (unsigned)crashes, os_host_name(crash.t),
            (unsigned)crash.c.srr0, (unsigned)crash.c.dar, (unsigned)crash.c.dsisr, (unsigned)crash.c.lr, (unsigned)crash.c.gpr[1]);
        for (int k = 0; k < 32; k++) say(" %08x", (unsigned)crash.c.gpr[k]);
        say("\ncalls");
        calls(crash.c.gpr[1]);
    }
    for (int k = 0; k < 3; k++) {
        say("core %d: seen %u s ago, was running %s pc %07x lr %07x calls", k, (unsigned)(now_s() - beats[k]), last[k].t ? os_host_name(last[k].t) : "nothing",
            (unsigned)last[k].pc, (unsigned)last[k].lr);
        calls(last[k].sp);
    }
    char request[160];
    ipc_now(request, sizeof request);
    say("%s\n", request);
    who_holds();
    system_stacks();                                            // (early: sometimes nothing after the first second comes through)
    reads_say(say);
    one_thread(OSGetDefaultThread(1), "MAIN PROGRAM");
    one_thread(&saver_thread, "SAVER");
    os_each_thread(running_thread);                             // what a core that stands still was doing: first
    os_each_thread(live_calls);
    live_calls(OSGetCurrentThread(), "this report");          // (to see that it reads stacks rightly)
    os_each_thread(one_thread);
    everyone();
    locks();
}
// Every thread of the console, not only ours: who used the cores in the last second. (No lock, for when all is stuck; at most 200, should the list be broken.)
// Who holds one of the console's own locks (those that are waited for with the core deaf to everything)? A core that waits for one that is never given back
// stands still for good. The console counts them in each thread's record (read from its code: a half word at 440, a bit in the word at 1492). And the locks of
// the stores of memory that Aroma's parts share: ZLAU_LOCKS=address of its list (hex; read from its code), three words each, the store first, its lock 32 on.
// Is the place in the record right? Once, at the start: take such a lock, read, give it back, read again. (Nothing may be written while it is held.)
static void who_holds_check(void) {
    static OSSpinLock lock;
    const OSThread *t = OSGetCurrentThread();
    OSInitSpinLock(&lock);
    uint32_t before = ((const volatile uint16_t *)t)[220];
    OSUninterruptibleSpinLock_Acquire(&lock);
    uint32_t held = ((const volatile uint16_t *)t)[220], flags = ((const volatile uint32_t *)t)[373], owner = *(const volatile uint32_t *)&lock;
    OSUninterruptibleSpinLock_Release(&lock);
    uint32_t after = ((const volatile uint16_t *)t)[220];
    printf("locks: counted %u before, %u with one held (flags %08x, owner %s), %u after: %s\n", (unsigned)before, (unsigned)held, (unsigned)flags, owner == (uint32_t)t ? "this thread" : "ANOTHER",
           (unsigned)after, held == before + 1 && after == before && (flags & 0x20000) ? "as expected" : "NOT AS EXPECTED");
}
static void who_holds(void) {
    OSThread *first = OSGetCurrentThread();
    uint32_t held = 0;
    for (int k = 0; k < 200 && first->activeLink.prev && valid((uint32_t)first->activeLink.prev); k++) first = first->activeLink.prev;
    int k = 0;
    for (OSThread *t = first; t && valid((uint32_t)t) && k < 200; t = t->activeLink.next, k++) {
        uint32_t n = ((const volatile uint16_t *)t)[220], flags = ((const volatile uint32_t *)t)[373];
        if (!n && !(flags & 0x20000)) continue;
        held++;
        say("LOCK HELD: by %s (%08x), %u, flags %08x, state %d, prio %d, cores %d, pc %07x lr %07x calls", os_host_name(t), (unsigned)(uint32_t)t, (unsigned)n, (unsigned)flags, t->state,
            (int)t->priority, t->attr & 7, (unsigned)t->context.srr0, (unsigned)t->context.lr);
        calls(t->context.gpr[1]);
        live_calls(t, "  its stack");
    }
    say("%u of %d threads hold a lock of the console\n", (unsigned)held, k);
    // The stack of whatever runs right now on each core, also threads that are not the game's
    k = 0;
    for (OSThread *t = first; t && valid((uint32_t)t) && k < 200; t = t->activeLink.next, k++) if (t->state == OS_THREAD_STATE_RUNNING) {
        say("RUNNING: %s / %.32s (%08x), prio %d, cores %d\n", os_host_name(t), t->name && valid((uint32_t)t->name) ? t->name : "-", (unsigned)(uint32_t)t, (int)t->priority, t->attr & 7);
        live_calls(t, "it");
    }
    // The lock of the console's scheduler, and from where it was last taken or given back (its own notes: read from its code)
    uint32_t base = coreinit_data();
    if (base && valid(base + 0x55e80)) for (int j = 0; j < 6; j++) {
        const volatile uint32_t *w = (const volatile uint32_t *)(base + 0x55e80);
        uint32_t owner = w[0], from = w[1];
        say("scheduler: %s%08x, last %s from %07x on core %u\n", owner ? "HELD by " : "free ", (unsigned)owner, from >> 31 ? "taken" : "given back", (unsigned)(from & 0x7ffffffc), (unsigned)(from & 3));
        OSSleepTicks(OSMillisecondsToTicks(3));
    }
    uint32_t list = getenv("ZLAU_LOCKS") ? (uint32_t)strtoul(getenv("ZLAU_LOCKS"), NULL, 16) : 0;
    for (int j = 0; list && j < 8 && OSIsAddressValid(list + 12u * (uint32_t)j); j++) {
        uint32_t store = *(const volatile uint32_t *)(list + 12u * (uint32_t)j);
        if (!store || !OSIsAddressValid(store) || !OSIsAddressValid(store + 47)) continue;
        const volatile uint32_t *w = (const volatile uint32_t *)store;
        say("store %08x (%08x): lock %08x %08x %08x %08x, %s; free list from %08x\n", (unsigned)store, (unsigned)w[0], (unsigned)w[8], (unsigned)w[9], (unsigned)w[10], (unsigned)w[11],
            w[8] && valid(w[8]) ? os_host_name((const OSThread *)w[8]) : "nobody's", (unsigned)w[16]);
        uint32_t at = w[16], n = 0;                              // does its list come to an end?
        while (at && OSIsAddressValid(at) && n < 100000) { at = ((const volatile uint32_t *)at)[3]; n++; }
        say("  %u free pieces%s\n", (unsigned)n, !at ? "" : n >= 100000 ? ", THE LIST DOESN'T END" : ", THE LIST LEADS OUT OF THE MEMORY");
    }
}
// The lock of the first of these stores, four times a second: does one thread keep it? Then who that is and where it stands, once, while the rest still runs. And
// if it only waits for its turn (ZLAU_LOCK_HELP=1): 3 s later it gets one, before everything else. If the lock comes free then, that was the cause.
// ZLAU_TEST_LOCK=seconds: a false store, whose lock a thread behind everything keeps while it is busy for that long (its own time, not the clock's)
static uint32_t false_list[3], false_store[20];
static int keeps_it(int argc, void *argv) {
    (void)argc; (void)argv;
    OSSleepTicks(OSSecondsToTicks(12));
    *(volatile uint32_t *)&false_store[8] = (uint32_t)OSGetCurrentThread();
    for (OSTime from = OSGetSystemTime(); OSGetSystemTime() - from < (OSTime)OSSecondsToTicks(atoi(getenv("ZLAU_TEST_LOCK")));) {}
    *(volatile uint32_t *)&false_store[8] = 0;
    return 0;
}
static void lock_watch(void) {
    static uint32_t list = 1, owner, looks, told;
    static OSThread *helped;
    static int32_t was;
    if (list == 1) list = getenv("ZLAU_LOCKS") ? (uint32_t)strtoul(getenv("ZLAU_LOCKS"), NULL, 16) : 0;
    if (getenv("ZLAU_TEST_LOCK") && list != (uint32_t)false_list) {
        static OSThread t;
        static uint8_t stack[8192] __attribute__((aligned(16)));
        false_list[0] = (uint32_t)false_store; list = (uint32_t)false_list;
        OSCreateThread(&t, keeps_it, 0, NULL, stack + sizeof stack, sizeof stack, 31, OS_THREAD_ATTRIB_AFFINITY_CPU2);
        OSSetThreadName(&t, "keeps it");
        OSResumeThread(&t);
    }
    if (!list || !valid(list)) return;
    uint32_t store = *(const volatile uint32_t *)list;
    if (!store || !valid(store) || !valid(store + 47)) return;
    uint32_t now = ((const volatile uint32_t *)store)[8];
    if (now != owner || !now) {
        if (looks >= 4) printf("lock: free again after about %u ms, frame %u\n", (unsigned)looks * 250, (unsigned)nvn_frame_count());
        if (helped) { OSSetThreadPriority(helped, was); helped = NULL; }
        owner = now; looks = 0;
        return;
    }
    looks++;
    OSThread *t = (OSThread *)now;
    bool real = valid(now) && valid(now + sizeof *t - 1) && t->tag == OS_THREAD_TAG;
    if (looks == 4 && told++ < 12) {
        printf("lock: KEPT for 1 s by %08x, frame %u%s\n", (unsigned)now, (unsigned)nvn_frame_count(), real ? "" : ": not a thread (any more)");
        if (real) {
            looking = true;
            say("lock: %s, state %d, prio %d (own %d), cores %d, suspended %d, holds %u, flags %08x, woken %llu, interrupts %08x\n", t->name && valid((uint32_t)t->name) ? t->name : "-",
                t->state, (int)t->priority, (int)t->basePriority, t->attr & 7, (int)t->suspendCounter, (unsigned)((const volatile uint16_t *)t)[220], (unsigned)((const volatile uint32_t *)t)[373],
                (unsigned long long)t->wakeCount, (unsigned)t->context.srr1);
            say("lock: stands at pc %08x lr %08x ctr %08x, r3 %08x r7 %08x r11 %08x r12 %08x, calls", (unsigned)t->context.srr0, (unsigned)t->context.lr, (unsigned)t->context.ctr, (unsigned)t->context.gpr[3],
                (unsigned)t->context.gpr[7], (unsigned)t->context.gpr[11], (unsigned)t->context.gpr[12]);
            calls(t->context.gpr[1]);
            rows_of_calls((uint32_t)t->stackEnd, (uint32_t)t->stackStart, "it");
            looking = false;
        }
    }
    int help = getenv("ZLAU_LOCK_HELP") ? atoi(getenv("ZLAU_LOCK_HELP")) : 0;             // (2: whatever it is doing, for a test in Cemu)
    if (looks >= 12 && real && !helped && help && (t->state == OS_THREAD_STATE_READY || help == 2)) {
        was = OSGetThreadPriority(t); helped = t;
        printf("lock: it waits for its turn: now it goes first\n");
        OSSetThreadPriority(t, 1);
    }
}
static void everyone(void) {
    static struct { OSThread *t; uint64_t used, woken; } was[200];
    OSThread *first = OSGetCurrentThread();
    uint32_t n = 0;
    for (int k = 0; k < 200 && first->activeLink.prev && valid((uint32_t)first->activeLink.prev); k++) first = first->activeLink.prev;
    for (OSThread *t = first; t && valid((uint32_t)t) && n < 200; t = t->activeLink.next) { was[n].t = t; was[n].used = t->coreTimeConsumedNs; was[n++].woken = t->wakeCount; }
    OSSleepTicks(OSMillisecondsToTicks(1000));
    say("\nall %u threads of the console: state, priority, cores, used in 1 s, woken\n", (unsigned)n);
    for (int busy = 1; busy >= 0; busy--)                       // first those that run or want to
        for (uint32_t k = 0; k < n; k++) {
            const OSThread *t = was[k].t;
            uint64_t used = t->coreTimeConsumedNs - was[k].used;
            if (((t->state & (OS_THREAD_STATE_RUNNING | OS_THREAD_STATE_READY)) || used > 1000000) != busy) continue;
            const char *name = t->name && valid((uint32_t)t->name) ? t->name : "-";
            say("%.24s: %d %d %d, %u us, %u; pc %07x lr %07x", name, t->state, (int)t->priority, t->attr & 7, (unsigned)(used / 1000), (unsigned)(t->wakeCount - was[k].woken),
                (unsigned)t->context.srr0, (unsigned)t->context.lr);
            if (busy) { say(" calls"); calls(t->context.gpr[1]); } else say("\n");
        }
}
static void look(uint32_t frame) {
    static uint32_t at[8], n, next = ~0u;
    if (next == ~0u) {
        const char *s = getenv("ZLAU_LOOK");
        for (; s && n < 8; s = strchr(s, ',') ? strchr(s, ',') + 1 : NULL) at[n++] = (uint32_t)atoi(s);
        next = 0;
    }
    extern void movie_look(void);
    extern int movie_stuck(void);
    static bool stuck;                                          // and by itself, once, if a movie doesn't end
    bool now = !stuck && movie_stuck();
    if (!now && (next >= n || frame < at[next])) return;
    if (now) stuck = true;
    while (next < n && frame >= at[next]) next++;
    printf("look: frame %u%s\n", (unsigned)frame, now ? ": A MOVIE DOESN'T END" : "");
    movie_look();
    kernel_dump_threads();
    looking = true;
    one_thread(OSGetDefaultThread(1), "MAIN PROGRAM");
    os_each_thread(one_thread);
    reads_say(say);
    everyone();
    looking = false;
    fflush(stdout);
}
// A core has been silent for a second and a half: what is it doing? Written to the log from another core, while the game goes on. (Some of these stops
// pass after five seconds; the report above is only for those that don't.)
static volatile uint32_t awake_count[3];                         // how often each core's watcher woke
static volatile uint32_t glimpsed[3], glimpsing;               // (whoever writes it down is silent itself for a second)
static void who_holds(void);
static void lock_watch(void);
static void glimpse(int k, uint32_t frame) {
    uint64_t from = OSGetSystemTime();
    printf("still: core %d is silent, frame %u; before that it was running %s pc %07x lr %07x\n", k, (unsigned)frame, last[k].t ? os_host_name(last[k].t) : "nothing", (unsigned)last[k].pc, (unsigned)last[k].lr);
    looking = true;
    who_holds();                                                // first: a second core may stand still soon, and then nothing more is written
    os_each_thread(running_thread);
    reads_say(say);
    system_stacks();
    everyone();
    looking = false;
    char text[160];
    gpu_state_text(text, sizeof text);
    printf("still: written in %u ms; %s\n", (unsigned)OSTicksToMilliseconds(OSGetSystemTime() - from), text);
    fflush(stdout);
}
// ZLAU_TEST_STILL=core,after so many seconds,for so many seconds: something more important than everything else keeps a core busy
static int in_the_way(int core, void *arg) {
    (void)core; (void)arg;
    int k, after, length;
    if (sscanf(getenv("ZLAU_TEST_STILL"), "%d,%d,%d", &k, &after, &length) != 3) return 0;
    OSSleepTicks(OSSecondsToTicks(after));
    for (OSTime from = OSGetSystemTime(); OSGetSystemTime() - from < (OSTime)OSSecondsToTicks(length);) {}
    return 0;
}
static void anew(void) {                                         // the whole console
    printf("watch: the console starts anew\n");
    OSSleepTicks(OSMillisecondsToTicks(1000));
    OSForceFullRelaunch();
    OSLaunchTitlel(OS_TITLE_ID_REBOOT, 0);
}
static uint32_t reboot_after(void) { return getenv("ZLAU_REBOOT") ? (uint32_t)atoi(getenv("ZLAU_REBOOT")) : 0; }
static int watch(int core, void *arg) {
    (void)arg;
    static uint32_t asked_plugins;
    static volatile uint32_t claimed_at, helped;
    static volatile bool made;
    char text[128];
    snprintf(text, sizeof text, "%d", core);                     // (the first use on a thread takes memory: do that while all is well)
    uint32_t frame = 0, since = now_s(), drawn = now_s(), start = now_s(), seen[3] = { 0 }, missed[3] = { 0 };
    OSTime woke = OSGetSystemTime();
    while (!done) {
        OSSleepTicks(OSMillisecondsToTicks(250));
        uint32_t s = now_s(), f = (uint32_t)nvn_frame_count();
        OSTime at = OSGetSystemTime();
        if (at - woke > (OSTime)OSMillisecondsToTicks(1500) && !main_away) printf("still: core %d is back after %u ms, frame %u\n", core, (unsigned)OSTicksToMilliseconds(at - woke), (unsigned)f);
        woke = at;
        glimpsed[core] = 0;
        beats[core] = s;
        awake_count[core]++;
        if (core == 1 && !glimpsing) lock_watch();
        for (int k = 0; k < 3; k++) { missed[k] = awake_count[k] == seen[k] ? missed[k] + 1 : 0; seen[k] = awake_count[k]; }     // (counted, not timed: in the HOME Menu all three rest)
        OSThread *t = os_interrupted((uint32_t)core);
        last[core].t = t;
        last[core].pc = t ? t->context.srr0 : 0; last[core].lr = t ? t->context.lr : 0; last[core].sp = t ? t->context.gpr[1] : 0;
        if (f != frame || main_away) { frame = f; since = s; }
        if (core == 2 && !crashes) look(f);
        for (int k = 0; k < 3; k++) if (k != core && missed[k] == 6 && f && !main_away && !crashes && !glimpsing && !os_swap(&glimpsed[k], 1)) { glimpsing = 1; glimpse(k, f); beats[core] = now_s(); woke = OSGetSystemTime(); glimpsing = 0; }
        if (core == 2 && !done && s != asked_plugins) { asked_plugins = s; os_plugins_look(); }
        if (core == 2 && screen_ours() && s >= drawn + (f ? 15 : 5) && !main_away && OSTryLockMutex(&screen)) {     // (not on the core of the game's main thread)
            drawn = s;
            if (!f) WHBLogPrintf("%u s: loading", (unsigned)(s - start));
            else WHBLogPrintf("%u s: frame %u of %u%s", (unsigned)(s - start), (unsigned)f, last_frame, f >= 2100 && f < 2100 + TIMING_FRAMES ? " (measuring)" : "");
            timing_summary(text, sizeof text);
            if (text[0] && f < 2200 + TIMING_FRAMES) WHBLogPrint(text);         // (if it freezes, these are not lost)
            WHBLogConsoleDraw();
            OSUnlockMutex(&screen);
        }
        const char *why = NULL;
        if (crashes) why = "a crash";
        else if (s > main_beat + MAIN_LIMIT) why = main_away ? "the main program stands still in the HOME button's code" : "the main program stands still";
        else if (s > since + (f ? FRAME_LIMIT : LOADING_LIMIT)) why = "no new frame";
        else if (s > saver_beat + MAIN_LIMIT && saver_beat && (!holding() || !os_stopping)) why = "the SD card thread stands still";
        else for (int k = 0; k < 3; k++) if (missed[k] > CORE_LIMIT * 4) why = "a core stands still";
        if (claimed && !made && s > claimed_at + 20 && !main_away && !os_swap(&helped, 1)) {
            say("\n(the report itself got stuck here)\n");       // another core shows as much as there is
            if (!screen_ours()) take_screen();
            for (;;) { show(); OSSleepTicks(OSMillisecondsToTicks(20000)); }
        }
        if (!why || claimed) continue;
        claimed_at = s;
        if (os_swap(&claimed, 1)) continue;
        make_report(why, f);
        made = true;
        static OSThread saver;
        static uint8_t stack[16384] __attribute__((aligned(16)));
        OSCreateThread(&saver, save, 0, NULL, stack + sizeof stack, sizeof stack, 2, (OSThreadAttributes)(1 << core));
        OSResumeThread(&saver);
        for (int k = 0; k < 20 && !saved; k++) OSSleepTicks(OSMillisecondsToTicks(500));
        bool dead = false;                                      // (without one of its cores the program can't end properly: it would only stop the network, too)
        for (int k = 0; k < 3; k++) dead |= now_s() > beats[k] + CORE_LIMIT;
        if (dead && reboot_after()) { OSSleepTicks(OSSecondsToTicks(reboot_after())); anew(); }
        if (main_away) return 0;                                // (really in the HOME Menu: nothing may be drawn, and nothing is wrong)
        for (int k = 0; k < 120 && saved > 0 && holding() && !all_saved; k++) OSSleepTicks(OSMillisecondsToTicks(500));
        if (saved > 0 && now_s() < main_beat + 5 && !dead) { wiiu_ended(3); return 0; }          // the main program can end it properly
        if (!screen_ours()) take_screen();
        for (;;) { show(); OSSleepTicks(OSMillisecondsToTicks(20000)); }
    }
    return 0;
}
uint32_t watch_report(uint32_t *from, char *to, uint32_t size) {
    uint32_t have = (uint32_t)report_size, n = *from < have ? have - *from : 0;
    if (n > size) n = size;
    memcpy(to, report + *from, n);
    return n;
}
void watch_state(char *to, uint32_t size) {
    uint32_t s = now_s();
    char drawing[160];
    gpu_state_text(drawing, sizeof drawing);
    snprintf(to, size, "frame %u; main %u s ago%s; saver %u s ago, %s; cores %u %u %u s ago; %s", (unsigned)nvn_frame_count(), (unsigned)(s - main_beat), main_away ? " (HOME code)" : "",
             (unsigned)(s - saver_beat), saver_step, (unsigned)(s - beats[0]), (unsigned)(s - beats[1]), (unsigned)(s - beats[2]), drawing);
}
void watch_crashes(int test) {
    static const struct { OSExceptionType type; OSExceptionCallbackFn f; } on[] = {
        { OS_EXCEPTION_TYPE_DSI, on_dsi }, { OS_EXCEPTION_TYPE_ISI, on_isi }, { OS_EXCEPTION_TYPE_PROGRAM, on_program },
        { OS_EXCEPTION_TYPE_ALIGNMENT, on_alignment }, { OS_EXCEPTION_TYPE_MACHINE_CHECK, on_machine }, { OS_EXCEPTION_TYPE_FLOATING_POINT, on_float } };
    for (unsigned k = 0; k < sizeof on / sizeof *on; k++) OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, on[k].type, on[k].f);
    if (test) try_crashes(test >= 2);
}
void watch_start(const char *result, unsigned frames) {
    static OSThread t[3];
    static uint8_t stack[3][16384] __attribute__((aligned(16)));
    snprintf(file_name, sizeof file_name, "%s_stuck.txt", result);
    last_frame = frames;
    main_beat = beats[0] = beats[1] = beats[2] = now_s();
    who_holds_check();
    if (getenv("ZLAU_TEST_STILL")) {
        static OSThread way;
        static uint8_t way_stack[8192] __attribute__((aligned(16)));
        if (OSCreateThread(&way, in_the_way, 0, NULL, way_stack + sizeof way_stack, sizeof way_stack, 0, (OSThreadAttributes)(1 << (atoi(getenv("ZLAU_TEST_STILL")) & 3)))) OSResumeThread(&way);
    }
    for (int k = 0; k < 3; k++) {
        OSCreateThread(&t[k], watch, k, NULL, stack[k] + sizeof stack[k], sizeof stack[k], 1, (OSThreadAttributes)(1 << k));
        OSResumeThread(&t[k]);
    }
}
void watch_main_alive(void) { main_beat = now_s(); }
void watch_main_away(bool away) {                                // around the HOME button's code: the screen may be taken away there
    if (away) { OSLockMutex(&screen); main_away = true; }
    else { main_beat = now_s(); main_away = false; OSUnlockMutex(&screen); }
}
static volatile uint32_t closing_at;
void watch_closing(void) { closing_at = now_s(); }
// From the network's thread, about twenty times a second. For tests that run by themselves over the network:
void watch_late(void) {
    static uint32_t told, stuck_at, reboot = ~0u;
    uint32_t s = now_s();
    if (reboot == ~0u) reboot = reboot_after();
    if (closing_at && s > closing_at + 15 && !told) {            // where does the closing stand still?
        told = 1;
        printf("closing: STANDS STILL\n");
        looking = true;
        one_thread(OSGetDefaultThread(1), "MAIN PROGRAM");
        everyone();
        looking = false;
    }
    if (!stuck_at && (told || claimed)) stuck_at = s;
    if (reboot && stuck_at && s > stuck_at + reboot) {           // ZLAU_REBOOT=seconds: after a freeze, once the report had that long to be fetched, the console starts anew
        stuck_at = s;
        anew();
    }
}
void watch_stop(void) { done = true; OSLockMutex(&screen); OSUnlockMutex(&screen); }
