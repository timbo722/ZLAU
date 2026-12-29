/*
 * kernel.c - our stand-in for the Switch's kernel: the game's memory map, its handles, start-up.
 * Threads and synchronization are in kthread.c.
 *
 * From ZLAA (Copyright (c) 2026 timbo722, MIT: see licenses/ZLAA-LICENSE).
 * Changed for ZLAU: os.h instead of pthreads; no shared-memory files; the call chain comes from the game's own stack frames.
 */
#include "kernel.h"
#include "guest_memory.h"
#include "ipc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <time.h>

KProcess kproc;
int ktrace, ktrace_wait;

/* ================================================================ memory map */
/* Sorted, non-overlapping list of mapped blocks. Anything not in the list is Free. */
typedef struct { uint64_t addr, size; int state, perm; } KBlock;
static KBlock *blocks;
static int nblocks, cap_blocks;
static OsMutex mem_lock = OS_MUTEX_INIT;   /* several threads may map at once */

static int host_perm(int state, int perm) {
    if (state == MEM_FREE || state == MEM_INACCESSIBLE) return GMEM_NONE;
    /* Game code is never run from this memory (the translated C runs instead), so "executable" just means readable. */
    return (perm & PERM_W) ? GMEM_READ | GMEM_WRITE : (perm & (PERM_R | PERM_X)) ? GMEM_READ : GMEM_NONE;
}

static int insert_block(int at, KBlock b) {
    if (nblocks == cap_blocks) {
        int ncap = cap_blocks ? cap_blocks * 2 : 256;
        KBlock *nb = realloc(blocks, ncap * sizeof *nb);
        if (!nb) return -1;
        blocks = nb;
        cap_blocks = ncap;
    }
    memmove(&blocks[at + 1], &blocks[at], (nblocks - at) * sizeof *blocks);
    blocks[at] = b;
    nblocks++;
    return 0;
}

static int kmem_map_locked(uint64_t addr, uint64_t size, int state, int perm) {
    uint64_t end = addr + size;
    if ((addr | size) & (GUEST_PAGE - 1) || size == 0 || end > ASPACE_END || end < addr) return -1;

    /* 1. cut out [addr, end) from every block it touches (a block may split in two) */
    for (int k = 0; k < nblocks; k++) {
        KBlock *b = &blocks[k];
        uint64_t b_end = b->addr + b->size;
        if (b_end <= addr || b->addr >= end) continue;
        if (b->addr < addr && b_end > end) {               /* new range is in the middle */
            KBlock tail = { end, b_end - end, b->state, b->perm };
            b->size = addr - b->addr;
            if (insert_block(k + 1, tail) != 0) return -1;
            break;
        }
        if (b->addr < addr) { b->size = addr - b->addr; continue; }       /* keep the front */
        if (b_end > end) { b->size = b_end - end; b->addr = end; continue; } /* keep the back */
        memmove(b, b + 1, (nblocks - k - 1) * sizeof *b);                    /* fully covered */
        nblocks--;
        k--;
    }
    /* 2. insert the new block in order (Free is simply "no block") */
    if (state != MEM_FREE) {
        int at = 0;
        while (at < nblocks && blocks[at].addr < addr) at++;
        if (insert_block(at, (KBlock){ addr, size, state, perm }) != 0) return -1;
    }
    /* 3. the real memory protection. Memory given back is thrown away, so using it again reads zeros. */
    if (state == MEM_FREE) return gmem_decommit(addr, size);
    return gmem_protect(addr, size, host_perm(state, perm));
}

int kmem_map(uint64_t addr, uint64_t size, int state, int perm) {
    os_lock(&mem_lock);
    int r = kmem_map_locked(addr, size, state, perm);
    os_unlock(&mem_lock);
    return r;
}

static void kmem_query_locked(uint64_t addr, uint64_t *base, uint64_t *size, int *state, int *perm) {
    if (addr >= ASPACE_END) {                       /* beyond our address space */
        *base = ASPACE_END; *size = 0 - ASPACE_END; *state = MEM_INACCESSIBLE; *perm = PERM_NONE;
        return;
    }
    uint64_t free_lo = 0, free_hi = ASPACE_END;
    for (int k = 0; k < nblocks; k++) {
        const KBlock *b = &blocks[k];
        if (addr >= b->addr && addr - b->addr < b->size) {
            *base = b->addr; *size = b->size; *state = b->state; *perm = b->perm;
            return;
        }
        if (b->addr + b->size <= addr) free_lo = b->addr + b->size;
        else { free_hi = b->addr; break; }
    }
    /* Neighbouring blocks with the same state would be merged by the real kernel; ours
     * may be split, which only means QueryMemory reports smaller pieces. */
    *base = free_lo; *size = free_hi - free_lo; *state = MEM_FREE; *perm = PERM_NONE;
}

void kmem_query(uint64_t addr, uint64_t *base, uint64_t *size, int *state, int *perm) {
    os_lock(&mem_lock);
    kmem_query_locked(addr, base, size, state, perm);
    os_unlock(&mem_lock);
}

static uint64_t find_free_locked(uint64_t lo, uint64_t hi, uint64_t size) {
    uint64_t at = lo;
    for (int k = 0; k < nblocks && at < hi; k++) {
        const KBlock *b = &blocks[k];
        if (b->addr + b->size <= at) continue;
        if (b->addr >= at + size) break;            /* the gap before this block fits */
        at = b->addr + b->size;
    }
    return (at + size <= hi && at + size > at) ? at : 0;
}

uint64_t kmem_map_free(uint64_t lo, uint64_t hi, uint64_t size, int state, int perm) {
    os_lock(&mem_lock);
    uint64_t at = find_free_locked(lo, hi, size);
    if (at && kmem_map_locked(at, size, state, perm) != 0) at = 0;
    os_unlock(&mem_lock);
    return at;
}

/* ================================================================ handles */
#define MAX_HANDLES 1024
static KHandle handles[MAX_HANDLES];
static uint16_t handle_gen[MAX_HANDLES];   /* one more each time a place is used again */
static OsMutex handle_lock = OS_MUTEX_INIT;

/* A handle is (how often the place was used << 15) | place, like the real kernel, so an old handle
 * (closed, then its place used again) doesn't silently refer to the new object. */
uint32_t khandle_new(int type, void *obj) {
    uint32_t h = 0;
    os_lock(&handle_lock);
    for (uint32_t k = 1; k < MAX_HANDLES; k++) {
        if (handles[k].type == KOBJ_NONE) {
            handles[k].type = type;
            handles[k].obj = obj;
            handle_gen[k] = (uint16_t)(handle_gen[k] % 0x7FFF + 1);    /* 1..0x7FFF */
            h = ((uint32_t)handle_gen[k] << 15) | k;
            break;
        }
    }
    os_unlock(&handle_lock);
    return h;
}

KHandle *khandle_get(uint32_t handle) {
    if (handle == HANDLE_CURRENT_THREAD) {
        KThread *t = kthread_current();
        return t ? &t->self : NULL;
    }
    if (handle == HANDLE_CURRENT_PROCESS) {
        static KHandle proc = { KOBJ_PROCESS, &kproc };
        return &proc;
    }
    uint32_t k = handle & 0x7FFF;
    if (k == 0 || k >= MAX_HANDLES || handles[k].type == KOBJ_NONE || handle >> 15 != handle_gen[k])
        return NULL;
    return &handles[k];
}

int khandle_close(uint32_t handle) {
    os_lock(&handle_lock);
    KHandle *h = khandle_get(handle);
    int r = -1;
    if (h && handle < HANDLE_CURRENT_PROCESS) {
        h->type = KOBJ_NONE;
        h->obj = NULL;
        r = 0;
    }
    os_unlock(&handle_lock);
    return r;
}

/* ================================================================ shared memory */
KSharedMemory *kshm_new(uint64_t size) {
    KSharedMemory *s = calloc(1, sizeof *s);
    if (!s) exit(1);
    s->size = (size + GUEST_PAGE - 1) & ~(GUEST_PAGE - 1);
    s->own = s->host = calloc(1, s->size);
    if (!s->own) { fprintf(stderr, "kernel: no memory for shared memory\n"); exit(1); }
    return s;
}

uint32_t kshm_handle(KSharedMemory *shm) { return khandle_new(KOBJ_SHARED_MEMORY, shm); }

/* ================================================================ thread-local storage */
static uint64_t tls_page, tls_next = GUEST_PAGE;    /* next free place in the current page */
static OsMutex tls_lock = OS_MUTEX_INIT;

uint64_t ktls_alloc(void) {
    os_lock(&tls_lock);
    if (tls_next == GUEST_PAGE) {
        uint64_t p = kmem_map_free(KMAP_BASE, KMAP_BASE + KMAP_SIZE, GUEST_PAGE, MEM_THREAD_LOCAL, PERM_RW);
        if (p) { tls_page = p; tls_next = 0; }
    }
    uint64_t slot = 0;
    if (tls_next < GUEST_PAGE) { slot = tls_page + tls_next; tls_next += 0x200; }
    os_unlock(&tls_lock);
    return slot;          /* new pages are all 0; places given back are not used again yet */
}

/* ================================================================ crash reports */
/* Who called whom: each function of the game leaves the caller's x29 at x29, and where to return at x29 + 8 */
void kernel_dump_calls(const CPU *c) {
    uint64_t pc = c->pc, lr = c->x[30], fp = c->x[29];
    fprintf(stderr, "call chain: %#" PRIx64 " (in f_%x), %#" PRIx64 " (in f_%x)", pc, (unsigned)dispatch_function_at((uint32_t)pc),
            lr, (unsigned)dispatch_function_at((uint32_t)lr));
    for (int i = 0; i < 40 && fp >= STACK_BASE && fp < HEAP_BASE + HEAP_SIZE - 16 && !(fp & 7); i++) {
        uint64_t next = g_ld64(fp), ret = g_ld64(fp + 8);
        fprintf(stderr, "%s%#" PRIx64 " (in f_%x)", i % 4 ? ", " : ",\n  ", ret, (unsigned)dispatch_function_at((uint32_t)ret));
        if (next <= fp) break;
        fp = next;
    }
    fprintf(stderr, "\n");
}

static void dump_cpu(const CPU *c) {
    for (int k = 0; k < 31; k++)
        fprintf(stderr, "  x%-2d %016" PRIx64 "%s", k, c->x[k], k % 4 == 3 ? "\n" : "");
    fprintf(stderr, "  sp  %016" PRIx64 "\n  nzcv %d%d%d%d  tpidr %" PRIx64 "  tpidrro %" PRIx64 "\n",
            c->sp, (int)(c->nzcv >> 31 & 1), (int)(c->nzcv >> 30 & 1), (int)(c->nzcv >> 29 & 1), (int)(c->nzcv >> 28 & 1), c->tpidr, c->tpidrro);
}

/* A C++ object's class in the game, from its table of functions (just before it is where the class is described, whose
 * second word is the name). NULL if p doesn't look like one. Reads only mapped memory. */
static const char *guest_class_name(uint64_t p) {
    uint64_t vt, ti, name;
    if (gmem_real_end && p + 8 > gmem_real_end) return NULL;                    /* (addresses without memory) */
    if (!(p >= 0x8000000 && p < 0xba32000) && !(p >= HEAP_BASE && p < HEAP_BASE + kproc.heap_size - 8)) return NULL;
    vt = g_ld64(p);
    if (vt < 0x8000008 || vt + 8 > 0xba32000) return NULL;
    ti = g_ld64(vt - 8);
    if (ti < 0x8000000 || ti + 16 > 0xba32000) return NULL;
    name = g_ld64(ti + 8);
    if (name < 0x8000000 || name + 64 > 0xba32000) return NULL;
    const char *s = (const char *)guest_mem + name;
    for (int i = 0; i < 64; i++) {                   /* text that can be printed and ends with a 0 */
        if (!s[i]) return i > 1 ? s : NULL;
        if (s[i] < 0x20 || s[i] > 0x7E) return NULL;
    }
    return NULL;
}

void kernel_dump_state(void) {
    KThread *t = kthread_current();
    if (t) {
        fprintf(stderr, "registers of thread %" PRIu64 ":\n", t->id);
        dump_cpu(&t->cpu);
        for (int i = 0; i < 31; i++) {               /* registers that point at C++ objects */
            const char *n = guest_class_name(t->cpu.x[i]);
            if (n) fprintf(stderr, "  x%d -> object of class %s\n", i, n);
        }
        kernel_dump_calls(&t->cpu);
    }
}

/* ================================================================ process setup */
static KThread *main_thread;

static int read_npdm(const char *exefs_dir) {
    char path[512];
    snprintf(path, sizeof path, "%s/main.npdm", exefs_dir);
    FILE *f = fopen(path, "rb");
    static uint8_t buf[0x1000];
    size_t n = f ? fread(buf, 1, sizeof buf, f) : 0;
    if (f) fclose(f);
    if (n < 0x80 || memcmp(buf, "META", 4) != 0) {
        fprintf(stderr, "kernel: %s missing or not an NPDM file\n", path);
        return -1;
    }
    uint32_t stack, aci_off;
    stack = le_ld32(buf + 0x1C);
    aci_off = le_ld32(buf + 0x70);
    kproc.main_priority = buf[0x0E];
    kproc.main_core = buf[0x0F];
    kproc.main_stack_size = (stack + GUEST_PAGE - 1) & ~(GUEST_PAGE - 1);
    if (aci_off + 0x18 <= n && memcmp(buf + aci_off, "ACI0", 4) == 0)
        kproc.program_id = le_ld64(buf + aci_off + 0x10);
    return 0;
}

int kernel_init(const char *exefs_dir, const GameImage *img) {
    ktrace = getenv("LAA_TRACE_SVC") != NULL;
    ktrace_wait = getenv("LAA_TRACE_WAIT") != NULL;
    ipc_trace = getenv("LAA_TRACE_IPC") != NULL;
    if (read_npdm(exefs_dir) != 0) return -1;
    kproc.image = *img;

    /* Program files: code (read + run), read-only data (read), data and zeroed memory (read + write) */
    for (int k = 0; k < img->count; k++) {
        const GameModule *m = &img->mods[k];
        uint64_t ro_end = m->data_off;          /* the read-only data runs up to where the data starts */
        if (kmem_map(m->base + m->text_off, m->ro_off - m->text_off, MEM_CODE, PERM_RX) != 0 ||
            kmem_map(m->base + m->ro_off, ro_end - m->ro_off, MEM_CODE, PERM_R) != 0 ||
            kmem_map(m->base + m->data_off, m->size - m->data_off, MEM_CODE_DATA, PERM_RW) != 0) {
            fprintf(stderr, "kernel: could not map module %s\n", m->name);
            return -1;
        }
    }

    /* The place for crash information (svcGetInfo 20) is one of the threads' own areas, as on a real Switch */
    kproc.user_exception_ctx = ktls_alloc();
    if (!kproc.user_exception_ctx) return -1;

    /* Main thread stack, at the top of the stack region */
    uint64_t stack = STACK_BASE + STACK_SIZE - kproc.main_stack_size;
    if (kmem_map(stack, kproc.main_stack_size, MEM_STACK, PERM_RW) != 0) return -1;

    for (int k = 0; k < 4; k++) {
        kproc.random_entropy[k] = ((uint64_t)rand() << 40) ^ ((uint64_t)rand() << 20) ^ (uint64_t)rand() ^
                                  (uint64_t)time(NULL) * 0x9E3779B97F4A7C15ull * (k + 1);
    }

    /* The first program file (rtld) starts first, as on a real Switch */
    const GameModule *first = &img->mods[0];
    main_thread = kthread_create_main(first->base + first->text_off, stack + kproc.main_stack_size,
                                      kproc.main_priority, kproc.main_core);
    if (!main_thread) return -1;
    printf("kernel: program %016" PRIx64 ", main thread prio %d core %d stack 0x%" PRIx64 " at 0x%" PRIx64
           ", TLS 0x%" PRIx64 "\n", kproc.program_id, main_thread->priority, main_thread->core,
           kproc.main_stack_size, stack, main_thread->tls);
    return 0;
}

int kernel_start_main(void) {
    printf("kernel: starting %s at 0x%" PRIx64 "\n", kproc.image.mods[0].name, main_thread->entry);
    fflush(stdout);
    return kthread_start_main(main_thread);
}

int kernel_wait_main(int timeout_ms) { return kthread_wait_main(main_thread, timeout_ms); }

volatile int kernel_settings_gen;

static volatile int suspended;

void kernel_set_suspended(int why, int on) { suspended = on ? suspended | why : suspended & ~why; }

int kernel_wait_resumed(void) {
    if (!suspended) return 0;
    while (suspended) os_sleep_ns(20000000);
    return 1;
}
