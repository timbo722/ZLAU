// The PC test build: the same program as on the Wii U, run on Linux.
//   zlau_pc <exefs folder> <romfs folder> [folder laid over romfs]       settings: LAA_* variables (see the services)
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#define _GNU_SOURCE
#include "arena.h"
#include "boot.h"
#include "guest_memory.h"
#include "kernel.h"
#include "links.h"
#include "timing.h"
#include <signal.h>
#include <stdio.h>
#include <string.h>

#ifndef PARTS                             // (the build names the parts it found)
#define PARTS(X) X(rtld) X(main_p0) X(main_p1) X(main_p2) X(main_p3) X(subsdk0) X(subsdk1) X(sdk)
#endif
#define DECLARE(p) const GameLibModule *mod_##p(void);
PARTS(DECLARE)

static OsMutex atomic_locks[64] = { [0 ... 63] = OS_MUTEX_INIT };
void rt_atomic_lock(uint32_t bucket) { os_lock(&atomic_locks[bucket]); }
void rt_atomic_unlock(uint32_t bucket) { os_unlock(&atomic_locks[bucket]); }

static void on_crash(int sig, siginfo_t *si, void *ctx) {
    (void)ctx;
    signal(sig, SIG_DFL);
    fprintf(stderr, "\nsignal %d at guest address %#llx\n", sig, (unsigned long long)((uint8_t *)si->si_addr - g_guest_base));
    kernel_dump_state();
    arena_report();
    raise(sig);
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: %s <exefs> <romfs> [overlay]\n", argv[0]); return 2; }
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct sigaction sa = { .sa_sigaction = on_crash, .sa_flags = SA_SIGINFO };
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
#define REGISTER(p) dispatch_register(mod_##p());
    PARTS(REGISTER)
    if (boot(argv[1], argv[2], argc > 3 ? argv[3] : NULL) != 0) return 1;
    int seconds = getenv("ZLAU_SECONDS") ? atoi(getenv("ZLAU_SECONDS")) : 0;
    for (int s = 0; (!seconds || s < seconds) && !kernel_wait_main(1000); s++) {}
    if (getenv("ZLAU_THREADS")) kernel_dump_threads();
    arena_report();
    gmem_report();
    links_check();
    uint32_t n;
    const FrameTime *f = timing_get(&n);
    for (uint32_t k = 0; k < n; k++)
        printf("time %u %u %u %u %u\n", f[k].frame, f[k].updates, f[k].busy_us, f[k].waited_us, f[k].wall_us);
    exit(0);
}
