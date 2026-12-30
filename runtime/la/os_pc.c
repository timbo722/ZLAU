// os.h on Linux (the PC test build).
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#define _GNU_SOURCE
#include "os.h"
#include <sched.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

void os_lock(OsMutex *m) { pthread_mutex_lock(m); }
void os_unlock(OsMutex *m) { pthread_mutex_unlock(m); }
void os_mutex_init(OsMutex *m) { pthread_mutex_init(m, NULL); }

struct OsWaiter { pthread_mutex_t m; pthread_cond_t c; int set; };
OsWaiter *os_waiter_new(void) {
    OsWaiter *w = calloc(1, sizeof *w);
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_mutex_init(&w->m, NULL);
    pthread_cond_init(&w->c, &a);
    return w;
}
static struct timespec spec(uint64_t ns) { return (struct timespec){ (time_t)(ns / 1000000000u), (long)(ns % 1000000000u) }; }
int os_wait(OsWaiter *w, int64_t timeout_ns) {
    // (a very long time is forever: adding it to the clock would overflow)
    struct timespec until = timeout_ns > 0 && timeout_ns < 1ll << 60 ? spec(os_now_ns() + (uint64_t)timeout_ns) : spec(0);
    int forever = timeout_ns < 0 || timeout_ns >= 1ll << 60, r = 0;
    pthread_mutex_lock(&w->m);
    while (!w->set && r == 0) r = forever ? pthread_cond_wait(&w->c, &w->m) : pthread_cond_timedwait(&w->c, &w->m, &until);
    r = w->set ? 0 : -1;
    w->set = 0;
    pthread_mutex_unlock(&w->m);
    return r;
}
void os_wake(OsWaiter *w) {
    pthread_mutex_lock(&w->m);
    w->set = 1;
    pthread_cond_signal(&w->c);
    pthread_mutex_unlock(&w->m);
}

int os_thread_start(void *(*fn)(void *), void *arg, size_t stack, int prio, int core, const char *name) {
    (void)prio; (void)core; (void)name;
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, sizeof(void *) == 8 ? 64u << 20 : stack);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int r = pthread_create(&t, &a, fn, arg);
    pthread_attr_destroy(&a);
    return r;
}
void os_thread_exit(void) { pthread_exit(NULL); }
void os_thread_priority(void *t, int prio) { (void)t; (void)prio; }
void os_thread_core(void *t, int core) { (void)t; (void)core; }
void *os_thread_self(void) { return NULL; }
static __thread void *current;
void os_set_current(void *p) { current = p; }
void *os_get_current(void) { return current; }

uint64_t os_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
uint64_t os_ticks_19m2(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 19200000u + (uint64_t)t.tv_nsec * 192u / 10000u;
}
void os_sleep_ns(int64_t ns) { struct timespec t = spec((uint64_t)ns); while (nanosleep(&t, &t) != 0) {} }
void os_sleep_until(uint64_t when) { struct timespec t = spec(when); clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL); }
void os_yield(void) { sched_yield(); }
int64_t os_local_time(void) {
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    return (int64_t)t + tm.tm_gmtoff;
}
#undef exit
void os_exit(int code) { fflush(NULL); _exit(code); }
bool os_memory_left(size_t size) { (void)size; return true; }
void os_no_memory(const char *what, size_t size) { fprintf(stderr, "no memory for %s: %u bytes\n", what, (unsigned)size); os_exit(1); }
