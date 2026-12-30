// os.h on the Wii U.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "os.h"
#include "main_wiiu.h"
#include <coreinit/alarm.h>
#include <coreinit/event.h>
#include <coreinit/memorymap.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>

static OSTime ticks(uint64_t ns);
void os_lock(OsMutex *m) { OSLockMutex(m); }
void os_unlock(OsMutex *m) { OSUnlockMutex(m); }
void os_mutex_init(OsMutex *m) { OSInitMutex(m); }

// malloc's lock. wut's switches interrupts off while a thread holds it or waits for it: if anything goes wrong in there, that whole
// core stands still and nothing can tell why. With an ordinary lock only the thread does. (wiiu.py puts it in the place of wut's.)
OsMutex malloc_lock = OS_MUTEX_INIT;
void __wrap___syscall_malloc_lock(struct _reent *r) { (void)r; OSLockMutex(&malloc_lock); }
void __wrap___syscall_malloc_unlock(struct _reent *r) { (void)r; OSUnlockMutex(&malloc_lock); }

struct OsWaiter { OSEvent e; volatile uint32_t due; OsWaiter *next; };

// Waiting with a time limit. OSWaitEventWithTimeout sets an alarm for every wait and takes it back after it, thousands of times a second. When the console
// froze, a core was last seen in there more than once. So instead: one alarm that is set once and rings every half millisecond. It wakes whoever's time is up.
static OsWaiter *volatile waiters;                               // (they are never freed)
static OSAlarm clock_alarm;
static bool own_clock = true;                                    // ZLAU_WAITS=system: the system's
static uint32_t clock_now(void) { return (uint32_t)(OSGetSystemTime() >> 6) | 1; }     // about microseconds; never 0
static void clock_rings(OSAlarm *a, OSContext *c) {              // (no floats in here)
    (void)a; (void)c;
    uint32_t now = clock_now();
    for (OsWaiter *w = waiters; w; w = w->next) {
        uint32_t due = w->due;
        if (due && (int32_t)(now - due) >= 0) OSSignalEvent(&w->e);     // (again each time until the thread has seen it)
    }
}
void os_own_clock(bool on) {
    own_clock = on;
    static bool set;
    if (on == set) return;
    set = on;
    if (!on) { OSCancelAlarm(&clock_alarm); return; }
    OSCreateAlarm(&clock_alarm);
    OSSetPeriodicAlarm(&clock_alarm, OSGetSystemTime(), OSMicrosecondsToTicks(500), clock_rings);
}
OsWaiter *os_waiter_new(void) {
    OsWaiter *w = calloc(1, sizeof *w);
    OSInitEvent(&w->e, FALSE, OS_EVENT_MODE_AUTO);
    do w->next = waiters; while (!os_put_if((volatile uint32_t *)&waiters, (uint32_t)w->next, (uint32_t)w));
    return w;
}
int os_wait(OsWaiter *w, int64_t timeout_ns) {
    if (timeout_ns < 0 || timeout_ns >= 1ll << 60) { OSWaitEvent(&w->e); return 0; }
    if (!own_clock) return OSWaitEventWithTimeout(&w->e, timeout_ns) ? 0 : -1;      // (nanoseconds, unlike most of coreinit)
    if (!timeout_ns) return -1;
    OSTime t = ticks((uint64_t)timeout_ns) >> 6;
    uint32_t due = (clock_now() + (t > 1 << 30 ? 1u << 30 : (uint32_t)t)) | 1;      // (at most 18 minutes: whoever wants more waits again)
    w->due = due;
    OSWaitEvent(&w->e);                                          // (may be an old wake: they all look again)
    w->due = 0;
    return t <= 1 << 30 && (int32_t)(clock_now() - due) >= 0 ? -1 : 0;
}
void os_wake(OsWaiter *w) { OSSignalEvent(&w->e); }

// ---- threads. The memory of one that ended is used again for a later one.
typedef struct Host { OSThread t; OSTime gone; struct Host *next; uint8_t *stack; size_t size; void *(*fn)(void *); void *arg; char name[32]; } Host;
static Host *hosts;
static uint32_t started;
#define UNUSED 0xA5C3A5C3u                                       // stacks are filled with this, to see how deep they were used
static OsMutex hosts_lock = OS_MUTEX_INIT;

// The Switch's 0..63 (the game uses 28..59) to the Wii U's 0..31: ours above the game's, the order kept.
static int priority(int p) { return p < 28 ? 4 + p / 7 : p > 59 ? 30 : 8 + (p - 28) * 22 / 31; }
static int entry(int argc, void *argv) {
    (void)argc;
    Host *h = argv;
    // very small numbers are kept, as on the Switch (the console would make them 0): the results were right more often in M2
    double zero = 0;
    __asm__ volatile("mtfsf 0x01,%0" : : "f"(zero));              // (Cemu lacks the shorter mtfsb0)
    h->fn(h->arg);
    return 0;
}
// the game's main thread is on core 0. Here core 1 is the one with the large cache (2 MiB, the others 512 KiB): swapped
static const uint8_t on[6] = { OS_THREAD_ATTRIB_AFFINITY_CPU1, OS_THREAD_ATTRIB_AFFINITY_CPU0, OS_THREAD_ATTRIB_AFFINITY_CPU2,
                               OS_THREAD_ATTRIB_AFFINITY_CPU0 | OS_THREAD_ATTRIB_AFFINITY_CPU1,                          // 3: whichever of the first two is free
                               OS_THREAD_ATTRIB_AFFINITY_ANY,                                                           // 4: any
                               OS_THREAD_ATTRIB_AFFINITY_CPU0 | OS_THREAD_ATTRIB_AFFINITY_CPU2 };                       // 5: any but the one with the large cache
int os_thread_start(void *(*fn)(void *), void *arg, size_t stack, int prio, int core, const char *name) {
    stack = (stack + 31) & ~(size_t)31;
    os_lock(&hosts_lock);
    Host *h = hosts;
    // (one that just ended may still be leaving its stack, on another core: it gets a second)
    for (OSTime now = OSGetSystemTime(); h; h = h->next) {
        if (!OSIsThreadTerminated(&h->t)) continue;
        if (!h->gone) h->gone = now;
        if (h->size >= stack && now - h->gone > (OSTime)OSSecondsToTicks(1)) break;
    }
    if (!h) {
        h = memalign(32, sizeof *h);
        uint8_t *s = memalign(32, stack);
        if (!h || !s) { os_unlock(&hosts_lock); fprintf(stderr, "os: no memory for a thread\n"); return -1; }
        h->stack = s; h->size = stack; h->next = hosts; hosts = h;
    }
    memset(&h->t, 0, sizeof h->t);
    h->gone = 0;
    for (uint32_t *w = (uint32_t *)h->stack; w < (uint32_t *)(h->stack + h->size); w++) *w = UNUSED;
    started++;
    h->fn = fn; h->arg = arg;
    snprintf(h->name, sizeof h->name, "%s", name ? name : "game");
    bool ok = OSCreateThread(&h->t, entry, 1, h, h->stack + h->size, h->size, priority(prio),
                             (core >= 0 && core < 6 ? on[core] : OS_THREAD_ATTRIB_AFFINITY_ANY) | OS_THREAD_ATTRIB_DETACHED);
    if (ok) { OSSetThreadName(&h->t, h->name); OSResumeThread(&h->t); }
    os_unlock(&hosts_lock);
    return ok ? 0 : -1;
}
void os_memory(void) {                                           // our own memory: the console has far less of it than Cemu
    uint32_t alive = 0, size = 0, deepest = 0, least = ~0u;
    const char *deep = "", *tight = "";
    for (Host *h = hosts; h; h = h->next) {
        const uint32_t *w = (const uint32_t *)h->stack + 4, *end = (const uint32_t *)(h->stack + h->size);
        while (w < end && *w == UNUSED) w++;                    // (the system keeps a mark in the first word)
        uint32_t left = (uint32_t)((const uint8_t *)w - h->stack), used = h->size - left;
        size += h->size;
        if (!OSIsThreadTerminated(&h->t)) alive++;
        if (used > deepest) { deepest = used; deep = h->name; }
        if (left < least) { least = left; tight = h->name; }
    }
    extern uint32_t own_total;
    struct mallinfo m = mallinfo();
    printf("own memory: %u KiB free; %u threads started, %u alive, stacks %u KiB, deepest %u KiB (%s), least left %u KiB (%s); edges %s\n",
           (unsigned)(m.fordblks + own_total - m.arena) >> 10, (unsigned)started, (unsigned)alive, (unsigned)size >> 10, (unsigned)deepest >> 10, deep, (unsigned)least >> 10, tight, gmem_edges_ok() ? "whole" : "OVERWRITTEN");
}
// Aroma's plugins have threads of their own in our program, with priority 16: before the game's helpers (19, 20). The one for files over the network sometimes
// loops without a pause; then the helpers on its core never ran again, and the game waited for them forever. So: behind the game, until it ends.
static struct { OSThread *t; int32_t was; uint64_t woken; uint32_t busy; } plugin[16];
static uint32_t nplugins;
static bool mine(uint32_t a) { return a >= 0x10000000 && a < 0x50000000; }
static OSThread *next_thread(OSThread *t) { t = t->activeLink.next; return t && (OSIsAddressValid((uint32_t)t) || mine((uint32_t)t)) ? t : NULL; }
// ftpiiu's thread rests while the game runs (ZLAU_PAUSE=0: it doesn't; ZLAU_PAUSE=name: another one does). (Tests 179 and 184: the one for files over the network took the lock of Aroma's store of memory, never gave
// it back, and ran in circles from then on.) It must hold none of the console's locks and none of its own.
// On the console OSSuspendThread only asks: the thread stops itself where it holds no lock of the console's, usually as it wakes, and the call waits for that. It then counts as
// READY, not as WAITING (in Cemu it stays WAITING). So what counts afterwards is only suspendCounter.
static OSThread *paused;
static uint32_t paused_woken;
static volatile uint32_t turns;                                  // of the stand-in, below
static uint32_t aroma_lock(void) {                               // who has the lock of that store now (ZLAU_LOCKS, see watch_wiiu.c)
    uint32_t list = getenv("ZLAU_LOCKS") ? (uint32_t)strtoul(getenv("ZLAU_LOCKS"), NULL, 16) : 0, store = list && OSIsAddressValid(list) ? *(const volatile uint32_t *)list : 0;
    return store && OSIsAddressValid(store) ? ((const volatile uint32_t *)store)[8] : 0;
}
static void pause_plugin(const char *which) {
    OSThread *t = NULL;
    for (uint32_t k = 0; k < nplugins; k++) if (!strcmp(OSGetThreadName(plugin[k].t), which)) t = plugin[k].t;
    if (!t) { printf("plugins: %s isn't here\n", which); return; }
    const char *why = "it never slept";
    for (int tries = 1; tries <= 100; tries++) {
        if (t->state == OS_THREAD_STATE_WAITING && !t->suspendCounter) {
            OSSuspendThread(t);
            why = t->suspendCounter < 1 ? "it didn't stop" : t->mutex ? "it waits for a mutex" : t->mutexQueue.head ? "it has a mutex" : ((const volatile uint16_t *)t)[220] ? "it has a lock of the console's"
                : aroma_lock() == (uint32_t)(uintptr_t)t ? "it has the lock of the store" : NULL;
            if (!why) {
                paused = t; paused_woken = (uint32_t)t->wakeCount;
                printf("plugins: %s rests until the game is over (try %d, state %d, woken %u times)\n", which, tries, t->state, (unsigned)t->wakeCount);
                return;
            }
            OSResumeThread(t);
        }
        OSSleepTicks(OSMillisecondsToTicks(1));
    }
    printf("plugins: %s could NOT be paused: %s\n", which, why);
}
void os_plugins_awake(void) {                                    // (once everything is on the card)
    OSThread *t = (OSThread *)(uintptr_t)os_swap((volatile uint32_t *)(void *)&paused, 0);      // (the saver and the main program both come here)
    if (!t) return;
    uint32_t was = turns, woken = (uint32_t)t->wakeCount;
    if (!OSIsThreadTerminated(t)) OSResumeThread(t);
    OSSleepTicks(OSMillisecondsToTicks(100));
    printf("plugins: awake again (woken %u times while it rested, %u times since)%s\n", (unsigned)(woken - paused_woken), (unsigned)((uint32_t)t->wakeCount - woken), !was ? "" : turns > was ? ", and at work" : ", but NOT AT WORK");
}
static int stands_in(int argc, void *argv) { (void)argc; (void)argv; for (;;) { free(malloc(64)); turns++; OSSleepTicks(OSMillisecondsToTicks(2)); } return 0; }     // ZLAU_PAUSE=stand-in: for Cemu, which has no plugins
void os_plugins_behind(void) {
    if (getenv("ZLAU_PAUSE") && !strcmp(getenv("ZLAU_PAUSE"), "stand-in")) {
        static OSThread t;
        static uint8_t stack[8192] __attribute__((aligned(16)));
        OSCreateThread(&t, stands_in, 0, NULL, stack + sizeof stack, sizeof stack, 16, OS_THREAD_ATTRIB_AFFINITY_CPU2);
        OSSetThreadName(&t, "stand-in");
        OSResumeThread(&t);
        plugin[nplugins].t = &t; plugin[nplugins++].was = 16;    // (Cemu doesn't list it with the others)
        OSSleepTicks(OSMillisecondsToTicks(50));
    }                                   // (before any thread of ours: all that are there now are others'. In front of 16 is the console's own, like the graphics chip's TCLInterrupt)
    OSThread *t = OSGetCurrentThread();
    for (int k = 0; k < 200 && t->activeLink.prev; k++) t = t->activeLink.prev;
    for (int k = 0; k < 200 && t && nplugins < 16; k++, t = next_thread(t)) {
        const char *name = OSGetThreadName(t);
        int32_t p = OSGetThreadPriority(t);
        if (t == OSGetCurrentThread() || p < 16 || p > 30 || !name || !strncmp(name, "{SYS", 4) || !strncmp(name, "Default", 7) || OSIsThreadTerminated(t)) continue;
        plugin[nplugins].t = t; plugin[nplugins++].was = p;
        printf("plugins: %s (%08x): cores %d, priority %d, now 31\n", name, (unsigned)(uintptr_t)t, t->attr & 7, (int)p);
        OSSetThreadPriority(t, 31);
    }
    const char *which = getenv("ZLAU_PAUSE") ? getenv("ZLAU_PAUSE") : "ftpiiu";
    if (strcmp(which, "0")) {
        pause_plugin(which);
        if (turns) { uint32_t was = turns; OSSleepTicks(OSMillisecondsToTicks(100)); printf("plugins: the stand-in had %u turns, %u more after that\n", (unsigned)was, (unsigned)(turns - was)); }
    }
}
void os_plugins_back(void) {
    for (uint32_t k = 0; k < nplugins; k++) if (!OSIsThreadTerminated(plugin[k].t)) OSSetThreadPriority(plugin[k].t, plugin[k].was);
    nplugins = 0;
}
void os_plugins_look(void) {                                     // once a second: does one of them never rest?
    for (uint32_t k = 0; k < nplugins; k++) {
        OSThread *t = plugin[k].t;
        if (t == paused) continue;
        uint64_t woken = t->wakeCount;
        bool busy = t->state == OS_THREAD_STATE_READY || t->state == OS_THREAD_STATE_RUNNING;
        busy = busy && woken - plugin[k].woken < 5;               // (one that waits for the game to rest has slept since the last look)
        if (busy && plugin[k].busy == 2) printf("plugins: %s NEVER RESTS (woken %u times in the last second)\n", OSGetThreadName(t), (unsigned)(woken - plugin[k].woken));
        if (!busy && plugin[k].busy >= 3) printf("plugins: %s rests again, after %u s\n", OSGetThreadName(t), (unsigned)plugin[k].busy);
        plugin[k].busy = busy ? plugin[k].busy + 1 : 0; plugin[k].woken = woken;
    }
}
volatile bool os_stopping;
void os_stop_all(void) {
    // Each stops at its next call to the Switch's system, where it holds nothing of the console's. A thread that is stopped
    // from outside may hold something the HOME Menu needs.
    os_stopping = true;
    OSSleepTicks(OSMillisecondsToTicks(1500));
    for (Host *h = hosts; h; h = h->next) if (!OSIsThreadTerminated(&h->t) && !h->t.suspendCounter) OSSetThreadPriority(&h->t, 31);
}
void os_stop_here(void) { for (;;) OSSuspendThread(OSGetCurrentThread()); }
// A thread that may use several cores counts for the one it was on last. It can move on to another core before anybody looks here: then it is missed.
OSThread *os_interrupted(uint32_t core) {                       // (no lock: threads are only ever added in front)
    OSThread *best = NULL;
    for (Host *h = hosts; h; h = h->next)
        if (h->t.state == OS_THREAD_STATE_READY && !h->t.suspendCounter && ((h->t.attr & 7) == 1u << core || ((h->t.attr >> core & 1) && h->t.context.upir == core)) && (!best || h->t.priority < best->priority)) best = &h->t;
    return best;
}
const char *os_host_name(const OSThread *t) {                       // (for the samples; no lock: called while all stands still)
    for (Host *h = hosts; h; h = h->next) if (&h->t == t) return h->name;
    return "?";
}
void os_each_thread(void (*f)(OSThread *t, const char *name)) {      // (no lock: for when all is stuck)
    for (Host *h = hosts; h; h = h->next) if (!OSIsThreadTerminated(&h->t)) f(&h->t, h->name);
}
void os_thread_exit(void) { OSExitThread(0); for (;;) {} }
void os_thread_priority(void *t, int prio) { OSSetThreadPriority(t, priority(prio)); }
void os_thread_core(void *t, int core) { if (core >= 0 && core < 6) OSSetThreadAffinity(t, on[core]); }
void *os_thread_self(void) { return OSGetCurrentThread(); }
void os_set_current(void *p) { OSSetThreadSpecific(OS_THREAD_SPECIFIC_0, p); }
void *os_get_current(void) { return OSGetThreadSpecific(OS_THREAD_SPECIFIC_0); }

// ---- time: the counter runs at 62,156,250 Hz (a quarter of the bus)
uint64_t os_now_ns(void) { return (uint64_t)OSGetSystemTime() * 32000u / 1989u; }
uint64_t os_ticks_19m2(void) { return (uint64_t)OSGetSystemTime() * 1024u / 3315u; }
static OSTime ticks(uint64_t ns) { return (OSTime)(ns / 32000u * 1989u + ns % 32000u * 1989u / 32000u); }
void os_sleep_ns(int64_t ns) { if (ns > 0) OSSleepTicks(ticks((uint64_t)ns)); else OSYieldThread(); }
void os_sleep_until(uint64_t when) { uint64_t now = os_now_ns(); if (when > now) os_sleep_ns((int64_t)(when - now)); }
void os_yield(void) { OSYieldThread(); }
int64_t os_local_time(void) { return OSTicksToSeconds(OSGetTime()) + 946684800; }      // (it counts from 2000)

#undef exit
void os_exit(int code) {                         // from any thread: the main program shuts down
    wiiu_ended(code);
    for (;;) OSSleepTicks(OSMillisecondsToTicks(1000));
}
// volatile: memory that is asked for and given back at once is left out by the compiler, and the answer is then always yes. (That is how the game could use up all of it
// and freeze: seen in Cemu and most likely on a real Wii U, 30 Dec 2026.)
bool os_memory_left(size_t size) {
    void *volatile p = malloc(size);
    bool left = p != NULL;
    free(p);
    return left;
}
void os_no_memory(const char *what, size_t size) {
    struct mallinfo m = mallinfo();
    fprintf(stderr, "no memory for %s: %u bytes; %u KiB taken from the system, %u in use, %u free in pieces\n", what, (unsigned)size, (unsigned)m.arena >> 10, (unsigned)m.uordblks >> 10,
            (unsigned)m.fordblks >> 10);
    os_exit(1);
}
