/*
 * kernel.h - a small stand-in for the Switch's operating system kernel (called Horizon).
 *
 * On a real Switch the game asks the kernel for things with the SVC instruction
 * ("supervisor call"): get memory, create threads, wait on events, talk to services.
 * Our translated game code calls recomp_svc() instead, and svc.c answers using what is
 * kept here: the game's memory map and its table of handles.
 *
 * Some words of the Switch's: a "handle" is a number that stands for something the kernel keeps. A "mutex" is a lock that
 * one thread at a time can hold. On a "condition variable" threads sleep until another one gives a signal.
 *
 * Where this is described: switchbrew.org/wiki/SVC.
 *
 * From ZLAA (Copyright (c) 2026 timbo722, MIT: see licenses/ZLAA-LICENSE).
 * Changed for ZLAU: 32-bit memory map, KThread starts with what the translated code needs, os.h instead of pthreads.
 */
#ifndef KERNEL_H
#define KERNEL_H

#include "recomp_runtime.h"
#include "../include/kernel.h"      /* the call cache */
#include "nso_loader.h"
#include <stddef.h>
#include <stdint.h>

/* ---- result codes: (description << 9) | module, kernel module = 1 ---- */
#define KRESULT(desc) (((desc) << 9) | 1)
#define R_SUCCESS              0
#define R_INVALID_SIZE         KRESULT(101)
#define R_INVALID_ADDRESS      KRESULT(102)
#define R_INVALID_CURRENT_MEM  KRESULT(106)
#define R_INVALID_HANDLE       KRESULT(114)
#define R_TIMED_OUT            KRESULT(117)
#define R_OUT_OF_RANGE         KRESULT(119)
#define R_INVALID_ENUM         KRESULT(120)
#define R_NOT_FOUND            KRESULT(121)
#define R_CANCELLED            KRESULT(118)
#define R_INVALID_STATE        KRESULT(125)
#define R_INVALID_PRIORITY     KRESULT(112)
#define R_OUT_OF_RESOURCE      KRESULT(103)

/* ---- the addresses we give the game: all below 4 GiB, because translated code uses 32-bit pointers ----
 * On a real Switch these regions are bigger. The game asks where they are (svcGetInfo), so it adapts.
 *   0x08000000  program files (rtld, main, subsdk0, subsdk1, sdk), up to 0x0ba32000
 *   0x0ba40000  addresses of functions that are ours (hle.c)
 *   0x0bb00000  what the kernel places itself: threads' own areas, shared memory
 *   0x0d700000  thread stacks, then svcMapMemory destinations
 *   0x0ea00000  heap (arena.c: only its first part is real memory)
 *   0xe0000000  nothing: where the game may look for free addresses for shared memory (svc.c) */
#define ASPACE_BASE    0x08000000ull
#define ASPACE_END     0x100000000ull
#define HLE_BASE       0x0BA40000ull     /* 16 bytes per function */
#define HLE_SLOTS      8192
#define KMAP_BASE      0x0BB00000ull
#define KMAP_SIZE      0x01C00000ull
#define STACK_BASE     0x0D700000ull
#define STACK_SIZE     0x01100000ull
#define ALIAS_BASE     0x0E800000ull
#define ALIAS_SIZE     0x00200000ull
#define HEAP_BASE      0x0EA00000ull
#define HEAP_SIZE      0xCD600000ull     /* a little over what the game takes: 3284 MiB */
#define ASLR_BASE      0xE0000000ull
#define ASLR_SIZE      0x10000000ull

/* ---- memory map, as svcQueryMemory reports it ---- */
enum {                                 /* what a stretch of memory is (the low byte of the Switch's MemoryState) */
    MEM_FREE = 0x00, MEM_CODE = 0x03, MEM_CODE_DATA = 0x04, MEM_HEAP = 0x05, MEM_SHARED = 0x06,
    MEM_ALIAS = 0x07, MEM_IPC = 0x0A, MEM_STACK = 0x0B, MEM_THREAD_LOCAL = 0x0C,
    MEM_TRANSFERRED = 0x0D, MEM_INACCESSIBLE = 0x10,
};
enum { PERM_NONE = 0, PERM_R = 1, PERM_W = 2, PERM_X = 4, PERM_RW = 3, PERM_RX = 5 };

/* Record that [addr, addr+size) now has this state and permission (replaces what was
 * there), and set the real memory protection to match. 0 on success. */
int kmem_map(uint64_t addr, uint64_t size, int state, int perm);
/* Describe the block containing addr (Free blocks are the gaps between mapped ones). */
void kmem_query(uint64_t addr, uint64_t *base, uint64_t *size, int *state, int *perm);
/* Find a free, page-aligned range of `size` bytes inside [lo, hi) and map it.
 * Returns its address, or 0 if there is no room. */
uint64_t kmem_map_free(uint64_t lo, uint64_t hi, uint64_t size, int state, int perm);

/* ---- handles: small numbers the game uses to name kernel objects (threads, events, sessions) ---- */
enum { KOBJ_NONE, KOBJ_THREAD, KOBJ_PROCESS, KOBJ_SESSION, KOBJ_WRITABLE_EVENT, KOBJ_READABLE_EVENT,
       KOBJ_TRANSFER_MEMORY, KOBJ_SHARED_MEMORY };

/* Memory shared between a service and the game (svcMapSharedMemory). The service writes through
 * `host`; when the game maps it, the contents move to where the game put it and `host` points there.
 * So services read `host` again each time they use it. */
typedef struct { uint64_t size; uint8_t *own, *volatile host; } KSharedMemory;
KSharedMemory *kshm_new(uint64_t size);            /* zero-filled; exits if out of memory */
uint32_t kshm_handle(KSharedMemory *shm);          /* a new handle to give the game */

/* Memory the game lends to a service (svcCreateTransferMemory). Our services can read the game's
 * memory directly, so this just remembers where it is. */
typedef struct { uint64_t addr, size; uint32_t perm; } KTransferMemory;
#define HANDLE_CURRENT_PROCESS 0xFFFF8000u   /* special handles that always mean "this thread" / "this process" */
#define HANDLE_CURRENT_THREAD  0xFFFF8001u

typedef struct {
    int type;
    void *obj;              /* points to the object (thread, session, ...) */
} KHandle;

uint32_t khandle_new(int type, void *obj);         /* 0 if the table is full */
KHandle *khandle_get(uint32_t handle);             /* NULL if not a valid handle */
int khandle_close(uint32_t handle);                /* 0 on success */
/* Each thread's own small area : one of 0x200 bytes per thread, cut from pages we set up. */
uint64_t ktls_alloc(void);                         /* 0 if out of memory */

/* One lock for all thread/sync state. Kernel code that sleeps holds it while deciding. */
void klock(void);
void kunlock(void);

/* ---- threads: each of the game's threads runs on a real thread of its own (kthread.c) ---- */
enum { WAIT_NONE, WAIT_MUTEX, WAIT_CONDVAR, WAIT_ADDRESS, WAIT_SYNC };
#define MAX_WAIT_HANDLES 64

struct KThread {
    /* must be the same as KThreadHead in runtime/include/kernel.h */
    DispatchCacheEntry *dcache;
    uint32_t dcache_mask;
    int core;

    CPU cpu;                /* this thread's registers */
    uint64_t id;
    uint64_t tls;           /* the game address of its own 0x200-byte area */
    uint64_t entry, arg, stack_top;
    int priority;
    uint32_t handle;
    int started, exited;

    /* while asleep in the kernel (only touched by who has the kernel lock) */
    int wait;               /* WAIT_* : what it is waiting for */
    uint64_t wait_seq;      /* when it started waiting: equal priorities wake in order */
    uint64_t wait_addr;     /* the address it waits on: a mutex, a condition variable or a counter */
    uint64_t mutex_addr;    /* WAIT_CONDVAR: the mutex to take back when signalled */
    uint32_t mutex_tag;     /* the value that marks this thread as a mutex's owner */
    uint32_t wait_handles[MAX_WAIT_HANDLES];
    int n_wait_handles;
    int cancel_pending;     /* svcCancelSynchronization arrived while not waiting */
    int woken;
    uint32_t wait_result;
    int wait_index;         /* WAIT_SYNC: which handle was signalled */
    uint64_t waited_ns;     /* asleep for so long in all (timing.c) */
    uint32_t waker;         /* the thread that ended its last wait (timing.c) */
    OsWaiter *waiter;       /* it sleeps on this */
    void *host_thread;

    KHandle self;           /* what HANDLE_CURRENT_THREAD means */
    void *ipc;              /* the message it is working on (ipc.c) */
};
_Static_assert(offsetof(KThread, dcache_mask) == offsetof(KThreadHead, dcache_mask) &&
               offsetof(KThread, core) == offsetof(KThreadHead, core), "KThread starts like KThreadHead");

KThread *kthread_current(void);
/* Make the main thread (not started), start it (0 on success), and wait up to timeout_ms
 * for it to exit (returns whether it has). */
void kthread_cores(void);                                       // (for the speed test: ZLAU_AB=core0)
KThread *kthread_create_main(uint64_t entry, uint64_t stack_top, int priority, int core);
int kthread_start_main(KThread *t);
int kthread_wait_main(KThread *t, int timeout_ms);

/* Events (svcCreateEvent): one object, a "writable" and a "readable" handle to it */
typedef struct { int signaled; char name[64]; } KEvent;   /* name: for debugging */
/* Something waitable changed (an event was signalled, a thread exited). */
void ksync_signal_all(void);
/* For services: an event they signal, and a new readable handle to give the game. */
KEvent *kevent_new(const char *name);
uint32_t kevent_readable_handle(KEvent *e);
void kevent_signal(KEvent *e);
void vi_vsync_now(bool wait_until_taken);
void kevent_clear(KEvent *e);
int kevent_handled(KEvent *e);   /* the game took its last signal and waits for the next */

/* The kernel calls for threads and waiting, in kthread.c */
void svc_create_thread(CPU *c);
void svc_start_thread(CPU *c);
void svc_exit_thread(CPU *c);
void svc_sleep_thread(CPU *c);
void svc_get_thread_priority(CPU *c);
void svc_set_thread_priority(CPU *c);
void svc_get_thread_core_mask(CPU *c);
void svc_set_thread_core_mask(CPU *c);
void svc_get_current_processor_number(CPU *c);
void svc_get_thread_id(CPU *c);
void svc_arbitrate_lock(CPU *c);
void svc_arbitrate_unlock(CPU *c);
void svc_wait_process_wide_key_atomic(CPU *c);
void svc_signal_process_wide_key(CPU *c);
void svc_wait_for_address(CPU *c);
void svc_signal_to_address(CPU *c);
void svc_wait_synchronization(CPU *c);
void svc_cancel_synchronization(CPU *c);
void svc_create_event(CPU *c);
void svc_signal_event(CPU *c);
void svc_clear_event(CPU *c);
void svc_reset_signal(CPU *c);

/* ---- the process ---- */
typedef struct {
    uint64_t program_id;
    int main_priority, main_core;
    uint64_t main_stack_size;
    uint64_t heap_size;                 /* current svcSetHeapSize size */
    uint64_t user_exception_ctx;        /* svcGetInfo(UserExceptionContextAddress) */
    uint64_t random_entropy[4];
    GameImage image;
} KProcess;

extern KProcess kproc;

/* Read main.npdm (the game's settings file), set up the memory map for the loaded program files,
 * create the main thread. Then kernel_start_main() starts the first file (rtld) like the real kernel,
 * on a new thread; kernel_wait_main() waits up to timeout_ms, returns 1 once the game ended. */
int kernel_init(const char *exefs_dir, const GameImage *img);
int kernel_start_main(void);
int kernel_wait_main(int timeout_ms);
void kernel_dump_threads(void);     /* every thread: what it waits for and its call chain */
void kernel_dump_calls(const CPU *c);
void kernel_dump_state(void);       /* registers and the call chain, for crash reports */
/* The app in the background (Android) or the pause menu open: the timers that drive the game (the screen's,
 * audio) wait in kernel_wait_resumed(), so the game stops when it next waits for the screen, as a Switch suspends
 * a game on HOME. Each reason is a bit; the game runs when none is set. kernel_wait_resumed() returns 1
 * if it waited (the caller's timer then restarts from now). */
enum { SUSPEND_BACKGROUND = 1, SUSPEND_MENU = 2 };
void kernel_set_suspended(int why, int on);
int kernel_wait_resumed(void);

/* Counts changes of the menu's settings (main.c sets them as LAA_* variables, then adds one): code
 * that reads a setting that can change while the game runs (the FPS counter, the volume) reads its
 * variable again when this changed */
extern volatile int kernel_settings_gen;

/* A log line per kernel call, when the LAA_TRACE_SVC setting is on */
extern int ktrace;
extern int ktrace_wait;     /* LAA_TRACE_WAIT: what threads go to sleep on */

#endif
