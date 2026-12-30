// What the services need from the machine they run on: locks, sleeping threads, clocks, memory.
// Two versions: os_pc.c (Linux, for testing) and os_wiiu.c.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#ifdef __WIIU__
#include <coreinit/mutex.h>
typedef OSMutex OsMutex;
#define OS_MUTEX_INIT { .tag = 0x6D557458u }
#else
#include <pthread.h>
typedef pthread_mutex_t OsMutex;
#define OS_MUTEX_INIT PTHREAD_MUTEX_INITIALIZER
#endif
void os_lock(OsMutex *m);
void os_unlock(OsMutex *m);
void os_mutex_init(OsMutex *m);

// Something one thread sleeps on until another wakes it. A wake that comes first isn't lost.
typedef struct OsWaiter OsWaiter;
OsWaiter *os_waiter_new(void);
int  os_wait(OsWaiter *w, int64_t timeout_ns);   // timeout < 0: forever. 0 = woken, -1 = timed out
void os_wake(OsWaiter *w);

// prio: the Switch's 0..63 (lower runs first), core: 0..2 or -1 for any
int  os_thread_start(void *(*fn)(void *), void *arg, size_t stack, int prio, int core, const char *name);
void os_thread_exit(void) __attribute__((noreturn));
void os_thread_priority(void *host_thread, int prio);
void os_thread_core(void *host_thread, int core);           // the Switch's number of it
void *os_thread_self(void);
void os_set_current(void *p);                    // one pointer per thread: our KThread
void *os_get_current(void);

uint64_t os_now_ns(void);                        // since some fixed moment
uint64_t os_ticks_19m2(void);                    // the same clock as the Switch's counter
void os_sleep_ns(int64_t ns);
void os_sleep_until(uint64_t when_ns);
void os_yield(void);
int64_t os_local_time(void);                     // seconds since 1970, local time

void os_exit(int code) __attribute__((noreturn));
void os_no_memory(const char *what, size_t size) __attribute__((noreturn));      /* says how much there is, and ends the game properly */
bool os_memory_left(size_t size);                                               /* is there still so much, in one piece? */

// One step that no other core can come between. Not the compiler's own (__atomic_...): they leave out the dcbst that the Wii U's CPU needs before every stwcx.
#ifdef __WIIU__
#include <coreinit/atomic.h>
static inline uint32_t os_add(volatile uint32_t *p, int32_t n) { return (uint32_t)OSAddAtomic((volatile int32_t *)p, n); }      // both return what was there before
static inline uint32_t os_swap(volatile uint32_t *p, uint32_t v) { return OSSwapAtomic(p, v); }
static inline int os_put_if(volatile uint32_t *p, uint32_t was, uint32_t v) { return OSCompareAndSwapAtomic(p, was, v) != 0; }
#else
static inline uint32_t os_add(volatile uint32_t *p, int32_t n) { return __atomic_fetch_add(p, (uint32_t)n, __ATOMIC_SEQ_CST); }
static inline uint32_t os_swap(volatile uint32_t *p, uint32_t v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
static inline int os_put_if(volatile uint32_t *p, uint32_t was, uint32_t v) { return __atomic_compare_exchange_n(p, &was, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
#endif
