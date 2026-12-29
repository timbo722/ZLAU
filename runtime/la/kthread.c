/*
 * kthread.c - the game's threads and the kernel calls that make threads wait for each other.
 *
 * Every game thread runs on a real thread of its own, so the game's threads really
 * run in parallel, as on the Switch's 4 cores. All waiting goes through one kernel lock:
 * a thread that has to sleep marks what it waits for (t->wait), then sleeps on its own
 * condition variable until another thread wakes it with a result.
 *
 * Mutexes and condition variables (what they are: kernel.h) are in the game's memory; the kernel only gets involved
 * when a thread has to wait. A mutex is a 32-bit "tag": 0 = free, otherwise the owner's
 * handle, with bit 30 set if other threads are waiting for it. The game's own code changes
 * the tag in one step that no other thread can get between, so the rules here must match the Switch's exactly.
 *
 * From ZLAA (Copyright (c) 2026 timbo722, MIT: see licenses/ZLAA-LICENSE).
 * Changed for ZLAU: os.h instead of pthreads, shared words in game memory are changed as the translated code does it, threads aren't tied to cores.
 */
#include "kernel.h"
#include "guest_memory.h"
#include "timing.h"
#include "pace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#define MUTEX_HAS_WAITERS 0x40000000u
#define MAX_THREADS 256
#define HOST_STACK_SIZE (128u << 10)  /* (the main thread: MAIN_STACK_SIZE) */
#define MAIN_STACK_SIZE (1u << 20)
#define DCACHE_ENTRIES DISPATCH_CACHE_SIZE

static OsMutex kernel_lock = OS_MUTEX_INIT;
static KThread *threads[MAX_THREADS];  /* live threads, and exited ones until their handle is closed */
static int nthreads;
static uint64_t next_thread_id = 0x51, wait_counter;

void klock(void) { os_lock(&kernel_lock); }
void kunlock(void) { os_unlock(&kernel_lock); }
KThread *kthread_current(void) { return os_get_current(); }

static void ret(CPU *c, uint32_t result) { c->x[0] = result; }

static KThread *thread_from_handle(uint32_t handle) {
    KHandle *h = khandle_get(handle);
    return h && h->type == KOBJ_THREAD ? h->obj : NULL;
}

/* Words in game memory. The game's own code changes them in one step that no other thread can get between, so the same functions are used here. */
static uint32_t word_get(CPU *c, uint64_t addr) { return (uint32_t)lda32(c, addr); }
static void word_set(CPU *c, uint64_t addr, uint32_t v) { stl32(c, addr, v); }
/* Change `old` to `v`; 0 if the word wasn't `old` */
static int word_swap(CPU *c, uint64_t addr, uint32_t old, uint32_t v) {
    while ((uint32_t)ldx32(c, addr) == old)
        if (!stx32(c, addr, v)) return 1;
    return 0;
}
static int bad_word_addr(uint64_t addr) { return (addr & 3) || addr >= guest_mem_size - 4; }

/* ================================================================ sleeping and waking */
/* Sleep until woken or the timeout (ns; negative = forever) passes. Kernel lock held. */
static uint32_t sleep_locked(KThread *t, int64_t timeout_ns) {
    t->woken = 0;
    t->wait_seq = ++wait_counter;
    if (timeout_ns == 0) {
        t->wait = WAIT_NONE;
        return R_TIMED_OUT;
    }
    uint64_t start = timeout_ns > 0 ? os_now_ns() : 0;
    int64_t left = timeout_ns;
    static const char *const kinds[] = { "nothing", "a mutex", "a condition", "an address", "events" };
    const char *kind = kinds[t->wait];
    uint32_t where = (uint32_t)(t->wait == WAIT_SYNC ? 0 : t->wait_addr);
    while (!t->woken) {
        kunlock();
        uint64_t slept = os_now_ns();
        if (timeline_on) timeline_note(NOTE_SLEEPS, (uint32_t)t->id, where);
        int timed_out = os_wait(t->waiter, left) != 0;
        t->waited_ns += os_now_ns() - slept;
        if (timeline_on) timeline_note(NOTE_RUNS, (uint32_t)t->id, 0);
        timing_waited(kind, where, slept);
        if (t->woken && where) timing_waited("  until thread", t->waker, slept);     // (the same time again, by who ended it)
        klock();
        /* (ZLAU) Signalled in time, but its mutex is still taken: it queues for that now, and no longer minds the time, as on the Switch.
         * Giving up here would lose the signal for the others who wait. */
        if (timed_out && !t->woken && t->wait == WAIT_MUTEX) { timeout_ns = left = -1; continue; }
        if (timed_out && !t->woken) {
            t->wait = WAIT_NONE;
            return R_TIMED_OUT;
        }
        if (timeout_ns > 0) {                        /* (an old wake: wait for the rest) */
            left = timeout_ns - (int64_t)(os_now_ns() - start);
            if (left < 0) left = 0;
        }
    }
    return t->wait_result;
}

static void wake_locked(KThread *t, uint32_t result) {
    t->wait = WAIT_NONE;
    t->wait_result = result;
    t->woken = 1;
    KThread *by = kthread_current();
    t->waker = by ? by->id : 0;
    if (timeline_on) timeline_note(NOTE_WOKEN, (uint32_t)t->id, (uint32_t)t->waker);
    os_wake(t->waiter);
}

/* The waiter that should go first: highest priority (lowest number), then longest waiting. */
static KThread *first_waiter(int kind, uint64_t addr) {
    KThread *best = NULL;
    for (int k = 0; k < nthreads; k++) {
        KThread *t = threads[k];
        if (t->wait != kind || t->wait_addr != addr) continue;
        if (!best || t->priority < best->priority ||
            (t->priority == best->priority && t->wait_seq < best->wait_seq))
            best = t;
    }
    return best;
}

static int count_waiters(int kind, uint64_t addr) {
    int n = 0;
    for (int k = 0; k < nthreads; k++) n += threads[k]->wait == kind && threads[k]->wait_addr == addr;
    return n;
}

/* ================================================================ threads */
/* A slot in threads[]: a new one, or one whose thread has exited and whose handle the game has
 * closed (nothing can refer to it any more). The old KThread is left allocated: its real
 * thread may still be on its way out. */
static int free_slot(void) {
    if (nthreads < MAX_THREADS) return nthreads++;
    for (int i = 0; i < nthreads; i++) {
        KThread *old = threads[i];
        KHandle *h = khandle_get(old->handle);
        if (old->exited && (!h || h->obj != old)) return i;
    }
    return -1;
}

static KThread *new_thread(uint64_t entry, uint64_t arg, uint64_t stack_top, int priority, int core) {
    int slot = free_slot();
    if (slot < 0) { fprintf(stderr, "kernel: too many threads\n"); return NULL; }
    KThread *t = calloc(1, sizeof *t);
    DispatchCacheEntry *cache = calloc(DCACHE_ENTRIES + 1, sizeof *cache);
    OsWaiter *waiter = os_waiter_new();
    if (!t || !cache || !waiter) { fprintf(stderr, "kernel: no memory for a thread\n"); return NULL; }
    t->dcache = cache;
    t->dcache_mask = DCACHE_ENTRIES - 1;
    t->waiter = waiter;
    t->self = (KHandle){ KOBJ_THREAD, t };
    t->tls = ktls_alloc();
    t->handle = khandle_new(KOBJ_THREAD, t);
    if (!t->tls || !t->handle) {
        fprintf(stderr, "kernel: can't create a thread: no %s\n", !t->tls ? "TLS slot" : "free handle");
        if (!threads[slot]) nthreads--;              /* it was a new slot: give it back */
        free(cache);
        free(t);
        return NULL;
    }
    t->entry = entry;
    t->arg = arg;
    t->stack_top = stack_top;
    t->priority = priority;
    t->core = core;
    t->id = next_thread_id++;
    threads[slot] = t;
    return t;
}

static void *thread_main(void *p) {
    KThread *t = p;
    os_set_current(t);
    t->host_thread = os_thread_self();
    CPU *c = &t->cpu;
    memset(c, 0, sizeof *c);
    c->mem = guest_mem;
    c->thread = t;
    c->excl_addr = ~0ull;
    c->sp = t->stack_top;
    c->tpidrro = t->tls;
    c->x[0] = t->arg;
    c->x[1] = t->handle;    /* only meaningful for the main thread */
    recomp_call_addr(c, t->entry);
    /* A thread function that returns would jump to whatever X30 held: the game's threads
     * always call svcExitThread instead, so returning here is treated the same way. */
    svc_exit_thread(c);
    return NULL;
}

// The game gives two more busy threads the core of its main thread. On the console that core is full and the third one is nearly idle, so they
// go there. ZLAU_CORE0=0: as the game has it.
// Not those with a higher priority (a lower number) than the main thread, the movie player's: on the Switch the main thread stands still until they wait.
// The helpers of the main thread that share a core with our drawing thread (a lower priority than the main thread's) may use the main thread's
// core as well while it waits, which is mostly for them (ZLAU_FREE=1). 2: and the two moved ones any core, just behind the main thread, which has
// the same priority. 3: all of them any but the main thread's core, whose large cache then stays its own; the main thread is
// faster that way, but it waits longer than that brings.
// 4: as 2, and the ones beside the drawing thread any core as well.
// 5: as 3, but with their own priority, before the drawing thread if that has ZLAU_DRAW_PRIORITY=46. 6: as 4, but all of them one place further back, so that
// they keep the order the game gave them (4 puts two of them level); the drawing thread then with ZLAU_DRAW_PRIORITY=46. The standard is 6 with 46: the fastest
// in the overworld and the village on the console, and no slower in the dungeon (2 with 45 was the standard before).
static int helpers_free(void) {
    static int how = -1;
    if (how < 0) how = getenv("ZLAU_FREE") ? atoi(getenv("ZLAU_FREE")) : 6;
    return how;
}
static int core_for(const KThread *t) {
    static int other = -1, first;
    const int either = helpers_free();
    if (other < 0) { const char *s = getenv("ZLAU_CORE0"); other = s && *s >= '0' && *s <= '2' ? *s - '0' : 2; first = threads[0]->priority; }     // (called for the main thread before any other)
    if (either && t->core == 1 && t->priority > first) return either == 3 || either == 5 ? 5 : either == 4 || either == 6 ? 4 : 3;
    if (either > 1 && t->core == 0 && t->id != 0x51 && t->priority >= first) return either == 3 || either == 5 ? 5 : 4;
    return t->core == 0 && t->id != 0x51 && t->priority >= first && !AB_OFF("core0") ? other : t->core;
}
void kthread_cores(void) {
    static uint8_t was;
    if (was == timing_off) return;
    was = timing_off;
    if (!timing_ab("core0")) return;
    klock();
    for (int i = 0; i < nthreads; i++) {
        KThread *t = threads[i];
        if (t && t->core == 0 && t->id != 0x51 && t->started && !t->exited && t->host_thread) os_thread_core(t->host_thread, core_for(t));
    }
    kunlock();
}

static int start_host_thread(KThread *t) {
    char name[24];
    snprintf(name, sizeof name, "game %u", (unsigned)t->id);
    int core = core_for(t);
    printf("kernel: thread %u: priority %d, core %d%s, begins at %#x (%#x)\n", (unsigned)t->id, t->priority, t->core, core != t->core ? " (moved)" : "", (unsigned)t->entry, (unsigned)t->arg);
    return os_thread_start(thread_main, t, t->id == 0x51 ? MAIN_STACK_SIZE : HOST_STACK_SIZE, t->priority + (core >= 4 && (helpers_free() == 6 || (t->priority == threads[0]->priority && helpers_free() != 5))), core, name);
}

KThread *kthread_create_main(uint64_t entry, uint64_t stack_top, int priority, int core) {
    klock();
    /* What the kernel passes to a new application's first instruction:
     * X0 = 0 (no exception info: a normal start), X1 = handle of the main thread. */
    KThread *t = new_thread(entry, 0, stack_top, priority, core);
    kunlock();
    return t;
}

int kthread_start_main(KThread *t) {
    /* It runs on its own thread with a big stack, like every game thread; the program ends
     * with svcExitProcess (which exits the program) or when the main thread exits. */
    klock();
    t->started = 1;
    int r = start_host_thread(t);
    kunlock();
    if (r != 0) fprintf(stderr, "kernel: could not start the main thread\n");
    return r;
}

int kthread_wait_main(KThread *t, int timeout_ms) {
    for (int ms = 0; !*(volatile int *)&t->exited && ms < timeout_ms; ms += 10) os_sleep_ns(10000000);
    return *(volatile int *)&t->exited;
}

/* 0x08 CreateThread(-, entry, arg, stack_top, priority, core) -> handle */
void svc_create_thread(CPU *c) {
    int prio = (int)(uint32_t)c->x[4], core = (int)(int32_t)c->x[5];
    if (prio < 0 || prio > 63) { ret(c, R_INVALID_PRIORITY); return; }
    if (core == -2) core = kproc.main_core;              /* -2: "the process's default core" */
    klock();
    KThread *t = new_thread(c->x[1], c->x[2], c->x[3], prio, core);
    kunlock();
    if (!t) { ret(c, R_OUT_OF_RESOURCE); return; }
    c->x[1] = t->handle;
    ret(c, R_SUCCESS);
}

/* 0x09 StartThread(handle) */
void svc_start_thread(CPU *c) {
    klock();
    KThread *t = thread_from_handle((uint32_t)c->x[0]);
    uint32_t r = !t ? R_INVALID_HANDLE : t->started ? R_INVALID_STATE : R_SUCCESS;
    if (r == R_SUCCESS) {
        t->started = 1;
        if (start_host_thread(t) != 0) r = R_OUT_OF_RESOURCE;
    }
    kunlock();
    ret(c, r);
}

/* 0x0A ExitThread(): never returns */
void svc_exit_thread(CPU *c) {
    (void)c;
    KThread *t = kthread_current();
    klock();
    t->exited = 1;
    kunlock();
    ksync_signal_all();                   /* WaitSynchronization on a thread ends when it exits */
    os_thread_exit();
}

/* 0x0B SleepThread(ns). 0, -1, -2 mean "let other threads run" (let others go first). */
void svc_sleep_thread(CPU *c) {
    int64_t ns = (int64_t)c->x[0];
    if (ns <= 0) {
        os_yield();
        return;
    }
    uint64_t slept = os_now_ns();
    os_sleep_ns(ns);
    kthread_current()->waited_ns += os_now_ns() - slept;
    timing_waited("the game sleeps", (uint32_t)ns, slept);
}

/* 0x0C GetThreadPriority(-, handle) -> priority */
void svc_get_thread_priority(CPU *c) {
    KThread *t = thread_from_handle((uint32_t)c->x[1]);
    if (!t) { ret(c, R_INVALID_HANDLE); return; }
    c->x[1] = (uint64_t)t->priority;
    ret(c, R_SUCCESS);
}

/* 0x0D SetThreadPriority(handle, priority). */
void svc_set_thread_priority(CPU *c) {
    KThread *t = thread_from_handle((uint32_t)c->x[0]);
    int prio = (int)(uint32_t)c->x[1];
    if (!t) { ret(c, R_INVALID_HANDLE); return; }
    if (prio < 0 || prio > 63) { ret(c, R_INVALID_PRIORITY); return; }
    klock();
    t->priority = prio;
    kunlock();
    if (t->host_thread) os_thread_priority(t->host_thread, prio);
    ret(c, R_SUCCESS);
}

/* 0x0E GetThreadCoreMask(-, -, handle) -> core, mask */
void svc_get_thread_core_mask(CPU *c) {
    KThread *t = thread_from_handle((uint32_t)c->x[2]);
    if (!t) { ret(c, R_INVALID_HANDLE); return; }
    c->x[1] = (uint64_t)(uint32_t)t->core;
    c->x[2] = 1ull << t->core;
    ret(c, R_SUCCESS);
}

/* 0x0F SetThreadCoreMask(handle, core, mask). We only note the core. */
void svc_set_thread_core_mask(CPU *c) {
    KThread *t = thread_from_handle((uint32_t)c->x[0]);
    int core = (int)(int32_t)c->x[1];
    if (!t) { ret(c, R_INVALID_HANDLE); return; }
    if (core >= 0 && core < 4) t->core = core;
    ret(c, R_SUCCESS);
}

/* 0x10 GetCurrentProcessorNumber() -> core (no result code) */
void svc_get_current_processor_number(CPU *c) { c->x[0] = (uint64_t)kthread_current()->core; }

/* 0x25 GetThreadId(-, handle) -> id */
void svc_get_thread_id(CPU *c) {
    KThread *t = thread_from_handle((uint32_t)c->x[1]);
    if (!t) { ret(c, R_INVALID_HANDLE); return; }
    c->x[1] = t->id;
    ret(c, R_SUCCESS);
}

/* ================================================================ mutexes */
/* Give the mutex at addr to its next waiter, or mark it free. Kernel lock held. */
static void release_mutex_locked(CPU *c, uint64_t addr) {
    KThread *next = first_waiter(WAIT_MUTEX, addr);
    if (!next) {
        word_set(c, addr, 0);
        return;
    }
    uint32_t tag = next->mutex_tag | (count_waiters(WAIT_MUTEX, addr) > 1 ? MUTEX_HAS_WAITERS : 0);
    word_set(c, addr, tag);
    wake_locked(next, R_SUCCESS);
}

/* 0x1A ArbitrateLock(owner tag, mutex addr, my tag): the game found the mutex taken and
 * set the "has waiters" bit; sleep until the owner hands it over. */
void svc_arbitrate_lock(CPU *c) {
    uint32_t owner = (uint32_t)c->x[0], self_tag = (uint32_t)c->x[2];
    uint64_t addr = c->x[1];
    if (bad_word_addr(addr)) { ret(c, R_INVALID_ADDRESS); return; }
    KThread *t = kthread_current();
    klock();
    if (!thread_from_handle(owner)) { kunlock(); ret(c, R_INVALID_HANDLE); return; }
    /* If the tag changed meanwhile (owner already released it), just let the game retry. */
    if (word_get(c, addr) != (owner | MUTEX_HAS_WAITERS)) {
        kunlock();
        ret(c, R_SUCCESS);
        return;
    }
    t->wait = WAIT_MUTEX;
    t->wait_addr = addr;
    t->mutex_tag = self_tag;
    uint32_t r = sleep_locked(t, -1);
    kunlock();
    ret(c, r);
}

/* 0x1B ArbitrateUnlock(mutex addr): the game is releasing a mutex that has waiters */
void svc_arbitrate_unlock(CPU *c) {
    uint64_t addr = c->x[0];
    if (bad_word_addr(addr)) { ret(c, R_INVALID_ADDRESS); return; }
    klock();
    release_mutex_locked(c, addr);
    kunlock();
    ret(c, R_SUCCESS);
}

/* ================================================================ condition variables */
/* 0x1C WaitProcessWideKeyAtomic(mutex addr, cv key, my tag, timeout): release the mutex
 * and wait on the condition variable (cv), in one step (so no signal can be missed). When
 * signalled, the thread gets the mutex back before it returns. */
void svc_wait_process_wide_key_atomic(CPU *c) {
    uint64_t mutex = c->x[0], key = c->x[1];
    uint32_t tag = (uint32_t)c->x[2];
    int64_t timeout = (int64_t)c->x[3];
    if (bad_word_addr(mutex) || bad_word_addr(key)) { ret(c, R_INVALID_ADDRESS); return; }
    KThread *t = kthread_current();
    klock();
    release_mutex_locked(c, mutex);
    word_set(c, key, 1);     /* "someone is waiting on this cv" */
    t->wait = WAIT_CONDVAR;
    t->wait_addr = key;
    t->mutex_addr = mutex;
    t->mutex_tag = tag;
    /* On timeout the thread does NOT hold the mutex: the game's code relocks it itself. */
    uint32_t r = sleep_locked(t, timeout);
    kunlock();
    ret(c, r);
}

/* 0x1D SignalProcessWideKey(cv key, count): wake up to `count` waiters (<= 0: all) */
void svc_signal_process_wide_key(CPU *c) {
    uint64_t key = c->x[0];
    int32_t count = (int32_t)c->x[1];
    klock();
    for (int n = 0; count <= 0 || n < count; n++) {
        KThread *t = first_waiter(WAIT_CONDVAR, key);
        if (!t) break;
        /* It must take its mutex back: if the mutex is free, take it now; otherwise
         * mark it as having waiters and queue up behind the owner. */
        uint32_t cur;
        do cur = word_get(c, t->mutex_addr);
        while (!word_swap(c, t->mutex_addr, cur, cur == 0 ? t->mutex_tag : cur | MUTEX_HAS_WAITERS));
        if (cur == 0) {
            wake_locked(t, R_SUCCESS);
        } else {
            t->wait = WAIT_MUTEX;
            t->wait_addr = t->mutex_addr;
        }
    }
    if (!first_waiter(WAIT_CONDVAR, key)) word_set(c, key, 0);
    kunlock();
}

/* ================================================================ address arbiter */
/* Lower-level waiting on a memory word (the game builds its own counters to wait on with these). */
enum { ARB_WAIT_IF_LESS_THAN, ARB_DECREMENT_AND_WAIT_IF_LESS_THAN, ARB_WAIT_IF_EQUAL };
enum { SIG_SIGNAL, SIG_INCREMENT_IF_EQUAL, SIG_MODIFY_BY_WAITING_COUNT_IF_EQUAL };

/* 0x34 WaitForAddress(addr, type, value, timeout) */
void svc_wait_for_address(CPU *c) {
    uint64_t addr = c->x[0];
    uint32_t type = (uint32_t)c->x[1];
    int32_t value = (int32_t)c->x[2];
    int64_t timeout = (int64_t)c->x[3];
    if (bad_word_addr(addr)) { ret(c, R_INVALID_ADDRESS); return; }
    if (type > ARB_WAIT_IF_EQUAL) { ret(c, R_INVALID_ENUM); return; }
    KThread *t = kthread_current();
    if (t->id == 0x51) { if (timing_on()) timing_main_waits(addr); else pace_main_waits(addr); }
    klock();
    int32_t cur = (int32_t)word_get(c, addr);
    int should_wait = type == ARB_WAIT_IF_EQUAL ? cur == value : cur < value;
    if (!should_wait) { kunlock(); ret(c, R_INVALID_STATE); return; }
    if (type == ARB_DECREMENT_AND_WAIT_IF_LESS_THAN)
        word_set(c, addr, (uint32_t)(cur - 1));
    t->wait = WAIT_ADDRESS;
    t->wait_addr = addr;
    uint32_t r = sleep_locked(t, timeout);
    kunlock();
    ret(c, r);
}

/* 0x35 SignalToAddress(addr, type, value, count) */
void svc_signal_to_address(CPU *c) {
    uint64_t addr = c->x[0];
    uint32_t type = (uint32_t)c->x[1];
    int32_t value = (int32_t)c->x[2], count = (int32_t)c->x[3];
    if (bad_word_addr(addr)) { ret(c, R_INVALID_ADDRESS); return; }
    if (type > SIG_MODIFY_BY_WAITING_COUNT_IF_EQUAL) { ret(c, R_INVALID_ENUM); return; }
    klock();
    if (type != SIG_SIGNAL) {
        int32_t new_value;
        if (type == SIG_INCREMENT_IF_EQUAL) {
            new_value = value + 1;
        } else {                 /* tells the game whether waiters remain after this signal */
            /* As the Switch does: with waiters, count those after the first (at most count + 1).
             * None: +1 (none left); up to count: -1; more: unchanged. Counting the first one too
             * (as we did) told the game's semaphores the wrong thing whenever threads waited. */
            int n = count_waiters(WAIT_ADDRESS, addr);
            if (count <= 0) new_value = n > 0 ? value - 2 : value + 1;
            else {
                int after_first = n - 1 < count + 1 ? n - 1 : count + 1;
                new_value = n == 0 || after_first == 0 ? value + 1 : after_first <= count ? value - 1 : value;
            }
        }
        if (!word_swap(c, addr, (uint32_t)value, (uint32_t)new_value)) {
            kunlock();
            ret(c, R_INVALID_STATE);
            return;
        }
    }
    for (int n = 0; count <= 0 || n < count; n++) {
        KThread *t = first_waiter(WAIT_ADDRESS, addr);
        if (!t) break;
        wake_locked(t, R_SUCCESS);
    }
    kunlock();
    ret(c, R_SUCCESS);
}

/* ================================================================ events and WaitSynchronization */
/* Is the object behind this handle signalled? (Kernel lock held.) */
static int handle_signaled(uint32_t handle, int *valid) {
    KHandle *h = khandle_get(handle);
    *valid = 1;
    if (h && h->type == KOBJ_READABLE_EVENT) return ((KEvent *)h->obj)->signaled;
    if (h && h->type == KOBJ_THREAD) return ((KThread *)h->obj)->exited;
    *valid = 0;
    return 0;
}

void ksync_signal_all(void) {
    klock();
    for (int k = 0; k < nthreads; k++) {
        KThread *t = threads[k];
        if (t->wait != WAIT_SYNC) continue;
        for (int i = 0; i < t->n_wait_handles; i++) {
            int valid;
            if (handle_signaled(t->wait_handles[i], &valid)) {
                t->wait_index = i;
                wake_locked(t, R_SUCCESS);
                break;
            }
        }
    }
    kunlock();
}

/* 0x18 WaitSynchronization(-, handles, count, timeout) -> index of the signalled one */
void svc_wait_synchronization(CPU *c) {
    uint64_t list = c->x[1];
    int32_t n = (int32_t)c->x[2];
    int64_t timeout = (int64_t)c->x[3];
    if (n < 0 || n > MAX_WAIT_HANDLES) { ret(c, R_OUT_OF_RANGE); return; }
    if (list > guest_mem_size - 4u * (uint32_t)n) { ret(c, R_INVALID_ADDRESS); return; }
    KThread *t = kthread_current();
    klock();
    t->n_wait_handles = n;
    for (int i = 0; i < n; i++) {
        t->wait_handles[i] = ld32(c, list + 4u * (uint32_t)i);
        int valid, sig = handle_signaled(t->wait_handles[i], &valid);
        if (!valid) {
            KHandle *h = khandle_get(t->wait_handles[i]);
            kunlock();
            if (h) {   /* a kind of object we can't wait on yet: say which */
                fprintf(stderr, "kernel: WaitSynchronization on handle type %d not supported\n", h->type);
                kernel_dump_state();
                exit(1);
            }
            ret(c, R_INVALID_HANDLE);
            return;
        }
        if (sig) {
            kunlock();
            c->x[1] = (uint64_t)i;
            ret(c, R_SUCCESS);
            return;
        }
    }
    if (t->cancel_pending) {
        t->cancel_pending = 0;
        kunlock();
        ret(c, R_CANCELLED);
        return;
    }
    if (ktrace_wait && timeout != 0) {
        fprintf(stderr, "wait: thread %" PRIu64 " sleeps on", t->id);
        for (int i = 0; i < n; i++) {
            KHandle *h = khandle_get(t->wait_handles[i]);
            fprintf(stderr, " [%s]", h->type == KOBJ_THREAD ? "thread exit" : ((KEvent *)h->obj)->name);
        }
        fprintf(stderr, " timeout %" PRId64 "\n", timeout);
    }
    t->wait = WAIT_SYNC;
    t->wait_addr = 0;
    uint32_t r = sleep_locked(t, timeout);
    kunlock();
    c->x[1] = r == R_SUCCESS ? (uint64_t)t->wait_index : 0;
    ret(c, r);
}

/* 0x19 CancelSynchronization(thread): interrupt its WaitSynchronization */
void svc_cancel_synchronization(CPU *c) {
    klock();
    KThread *t = thread_from_handle((uint32_t)c->x[0]);
    if (t) {
        if (t->wait == WAIT_SYNC) wake_locked(t, R_CANCELLED);
        else t->cancel_pending = 1;
    }
    kunlock();
    ret(c, t ? R_SUCCESS : R_INVALID_HANDLE);
}

/* 0x45 CreateEvent() -> writable handle, readable handle */
void svc_create_event(CPU *c) {
    KEvent *e = calloc(1, sizeof *e);
    if (e) snprintf(e->name, sizeof e->name, "game event");
    uint32_t w = e ? khandle_new(KOBJ_WRITABLE_EVENT, e) : 0;
    uint32_t r = w ? khandle_new(KOBJ_READABLE_EVENT, e) : 0;
    if (!r) { ret(c, R_OUT_OF_RESOURCE); return; }   /* (leaks on this unlikely path) */
    c->x[1] = w;
    c->x[2] = r;
    ret(c, R_SUCCESS);
}

static KEvent *event_from_handle(uint32_t handle, int writable_ok, int readable_ok) {
    KHandle *h = khandle_get(handle);
    if (!h) return NULL;
    if ((h->type == KOBJ_WRITABLE_EVENT && writable_ok) || (h->type == KOBJ_READABLE_EVENT && readable_ok))
        return h->obj;
    return NULL;
}

KEvent *kevent_new(const char *name) {
    KEvent *e = calloc(1, sizeof *e);
    if (!e) { fprintf(stderr, "kernel: out of memory\n"); exit(1); }
    snprintf(e->name, sizeof e->name, "%s", name);
    return e;
}

/* Has the game dealt with the event's last signal: is it cleared, and a thread asleep on it again? */
void kevent_tell(KEvent *e) {               // who is there for it, for the log (written once the lock is free: the log may need it)
    char text[400] = "";
    size_t n = 0;
    klock();
    int signaled = e->signaled;
    for (int k = 0; k < nthreads; k++) for (int i = 0; threads[k]->wait == WAIT_SYNC && i < threads[k]->n_wait_handles && n < sizeof text - 60; i++) {
        KHandle *h = khandle_get(threads[k]->wait_handles[i]);
        if (h && h->obj == e) n += (size_t)snprintf(text + n, sizeof text - n, " thread %u waits for it (handle type %d);", (unsigned)threads[k]->id, h->type);
    }
    kunlock();
    printf("event: signalled %d;%s\n", signaled, text);
}
int kevent_handled(KEvent *e) {
    int handled = 0;
    klock();
    for (int k = 0; k < nthreads && !e->signaled && !handled; k++) {
        KThread *t = threads[k];
        if (t->wait != WAIT_SYNC) continue;
        for (int i = 0; i < t->n_wait_handles; i++) {
            KHandle *h = khandle_get(t->wait_handles[i]);
            if (h && h->type == KOBJ_READABLE_EVENT && h->obj == e) handled = 1;
        }
    }
    kunlock();
    return handled;
}

uint32_t kevent_readable_handle(KEvent *e) { return khandle_new(KOBJ_READABLE_EVENT, e); }

void kevent_signal(KEvent *e) {
    klock();
    e->signaled = 1;
    kunlock();
    ksync_signal_all();
}

void kevent_clear(KEvent *e) {
    klock();
    e->signaled = 0;
    kunlock();
}

/* 0x11 SignalEvent(writable handle) */
void svc_signal_event(CPU *c) {
    KEvent *e = event_from_handle((uint32_t)c->x[0], 1, 0);
    if (!e) { ret(c, R_INVALID_HANDLE); return; }
    klock();
    e->signaled = 1;
    kunlock();
    ksync_signal_all();
    ret(c, R_SUCCESS);
}

/* 0x12 ClearEvent(either handle) */
void svc_clear_event(CPU *c) {
    KEvent *e = event_from_handle((uint32_t)c->x[0], 1, 1);
    if (!e) { ret(c, R_INVALID_HANDLE); return; }
    klock();
    e->signaled = 0;
    kunlock();
    ret(c, R_SUCCESS);
}

/* 0x17 ResetSignal(readable handle): clear it, but fail if it wasn't signalled */
void svc_reset_signal(CPU *c) {
    KEvent *e = event_from_handle((uint32_t)c->x[0], 0, 1);
    if (!e) { ret(c, R_INVALID_HANDLE); return; }
    klock();
    uint32_t r = e->signaled ? R_SUCCESS : R_INVALID_STATE;
    e->signaled = 0;
    kunlock();
    ret(c, r);
}

void kernel_dump_threads(void) {
    static const char *const waits[] = { "running", "mutex", "condition variable", "address", "events" };
    for (int i = 0; i < nthreads; i++) {
        KThread *t = threads[i];
        if (t->exited || !t->started) continue;
        fprintf(stderr, "thread %u prio %d core %d: %s %#llx, ", (unsigned)t->id, t->priority, t->core, waits[t->wait],
                (unsigned long long)t->wait_addr);
        for (int k = 0; t->wait == WAIT_SYNC && k < t->n_wait_handles; k++) {
            KHandle *h = khandle_get(t->wait_handles[k]);
            if (h) fprintf(stderr, "[%s] ", h->type == KOBJ_THREAD ? "thread exit" : ((KEvent *)h->obj)->name);
        }
        if ((t->wait == WAIT_MUTEX || t->wait == WAIT_CONDVAR || t->wait == WAIT_ADDRESS) && !bad_word_addr(t->wait_addr)) {
            uint32_t v = g_ld32(t->wait_addr);
            KThread *o = t->wait == WAIT_MUTEX ? thread_from_handle(v & ~MUTEX_HAS_WAITERS) : NULL;
            fprintf(stderr, "= %#x ", (unsigned)v);
            if (o) fprintf(stderr, "(thread %u's) ", (unsigned)o->id);
        }
        kernel_dump_calls(&t->cpu);
    }
}
