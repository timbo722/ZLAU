/*
 * ipc.c - read the messages the game sends to services, run the command, write the reply.
 * What a message looks like (numbers of 32 bits, lowest byte first; "#" = how many), switchbrew.org/wiki/IPC_Marshalling.
 * X, A, B, W and C are the Switch's names for kinds of buffers (pieces of memory that are passed along):
 *
 *   number 0    kind | #X<<16 | #A<<20 | #B<<24 | #W<<28
 *   number 1    how long the data is | kind of C<<10 | are there handles?<<31
 *   [handles: whether the sender's process number is there, #copied, #moved; then all of those]
 *   where each X is (2 numbers each), each A, B, W (3 numbers each)
 *   the data, starting at the next multiple of 16 bytes:
 *       [16 bytes about the object meant, if the session is a domain, see below]
 *       "SFCI", version, number of the command, a mark; then what the command needs
 *       [numbers of objects passed in (domain only)]
 *   where each C is (2 numbers each): where the game wants small results written
 *
 * From ZLAA (Copyright (c) 2026 timbo722, MIT: see licenses/ZLAA-LICENSE).
 * Changed for ZLAU: byte order; each thread's message is kept with its KThread.
 */
#include "ipc.h"
#include "kernel.h"
#include "guest_memory.h"
#include "services/services.h"
#include "nvn/nvn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

int ipc_trace;
/* Services are called from whichever game thread sends the request; one lock keeps two
 * threads from changing sessions and service state at the same time. */
static OsMutex ipc_lock = OS_MUTEX_INIT;

#define SFCI 0x49434653u   /* "SFCI": CMIF request */
#define SFCO 0x4F434653u   /* "SFCO": CMIF response */
#define MAX_DOMAIN_OBJECTS 64

enum { MSG_CLOSE = 2, MSG_REQUEST = 4, MSG_CONTROL = 5, MSG_REQUEST_CTX = 6, MSG_CONTROL_CTX = 7 };

/* A domain: a table of objects, numbered from 1. Cloned sessions share it. */
typedef struct {
    ServiceObject *objs[MAX_DOMAIN_OBJECTS];   /* object id k is objs[k] */
    int refs;                                  /* sessions using it */
} Domain;

/* A session: the game's end of a connection. Its object is `root`; once converted to a
 * domain, requests name an object in `domain` instead. */
typedef struct {
    ServiceObject *root;
    Domain *domain;                            /* NULL until ConvertCurrentObjectToDomain */
} Session;

/* ================================================================ objects */
ServiceObject *ipc_new_object(const ServiceType *type, void *state) {
    ServiceObject *o = calloc(1, sizeof *o);
    if (!o) { fprintf(stderr, "ipc: out of memory\n"); exit(1); }
    o->type = type;
    o->state = state;
    return o;
}

static void obj_ref(ServiceObject *o) { o->refs++; }
static void obj_unref(ServiceObject *o) {
    if (--o->refs > 0) return;
    if (o->type->destroy) o->type->destroy(o);
    free(o);
}

static uint32_t new_session(ServiceObject *root, Domain *domain) {
    Session *s = calloc(1, sizeof *s);
    if (!s) return 0;
    s->root = root;
    obj_ref(root);
    s->domain = domain;
    if (domain) domain->refs++;
    uint32_t h = khandle_new(KOBJ_SESSION, s);
    if (!h) { obj_unref(root); if (domain) domain->refs--; free(s); }
    return h;
}

void ipc_close_session(void *session) {
    Session *s = session;
    os_lock(&ipc_lock);
    if (s->domain && --s->domain->refs == 0) {
        for (int k = 1; k < MAX_DOMAIN_OBJECTS; k++)
            if (s->domain->objs[k]) obj_unref(s->domain->objs[k]);
        free(s->domain);
    }
    obj_unref(s->root);
    free(s);
    os_unlock(&ipc_lock);
}

static int domain_add(Domain *d, ServiceObject *o) {
    for (int k = 1; k < MAX_DOMAIN_OBJECTS; k++) {
        if (!d->objs[k]) { d->objs[k] = o; obj_ref(o); return k; }
    }
    fprintf(stderr, "ipc: domain is full\n");
    exit(1);
}

/* ================================================================ helpers for services */
uint64_t ipc_in64(const IpcCall *call, uint32_t off) {
    uint64_t v = 0;
    if (off + 8 <= call->in_size) v = le_ld64(call->in + off);
    return v;
}
uint32_t ipc_in32(const IpcCall *call, uint32_t off) {
    uint32_t v = 0;
    if (off + 4 <= call->in_size) v = le_ld32(call->in + off);
    return v;
}

static void out_raw(IpcCall *call, const void *p, uint32_t n, uint32_t align) {
    uint32_t at = (call->out_size + align - 1) & ~(align - 1);
    if (at + n > sizeof call->out) { fprintf(stderr, "ipc: reply too big\n"); exit(1); }
    memset(call->out + call->out_size, 0, at - call->out_size);
    memcpy(call->out + at, p, n);
    call->out_size = at + n;
}
void ipc_out32(IpcCall *call, uint32_t v) { uint8_t b[4]; le_st32(b, v); out_raw(call, b, 4, 4); }
void ipc_out64(IpcCall *call, uint64_t v) { uint8_t b[8]; le_st64(b, v); out_raw(call, b, 8, 8); }
void ipc_out_bytes(IpcCall *call, const void *p, uint32_t n) { out_raw(call, p, n, 1); }

void ipc_out_handle(IpcCall *call, uint32_t handle, int move) {
    if (move) call->out_move[call->n_out_move++] = handle;
    else call->out_copy[call->n_out_copy++] = handle;
}

void ipc_out_object(IpcCall *call, ServiceObject *obj) {
    if (call->in_domain) {
        call->out_objects[call->n_out_objects++] = obj;   /* gets its number when the reply is written */
    } else {
        uint32_t h = new_session(obj, NULL);
        if (!h) { fprintf(stderr, "ipc: out of handles\n"); exit(1); }
        ipc_out_handle(call, h, 1);
    }
}

IpcBuffer ipc_out_buffer(const IpcCall *call, int index) {
    if (index < call->n_b && call->b[index].size) return call->b[index];
    if (index < call->n_c) return call->c[index];
    return (IpcBuffer){ 0, 0 };
}
IpcBuffer ipc_in_buffer(const IpcCall *call, int index) {
    if (index < call->n_a && call->a[index].size) return call->a[index];
    if (index < call->n_x) return call->x[index];
    return (IpcBuffer){ 0, 0 };
}

void *ipc_guest_ptr(uint64_t addr, uint64_t size) {
    if (addr > guest_mem_size || size > guest_mem_size - addr) return NULL;
    return guest_mem + addr;
}

void ipc_unknown_command(ServiceObject *self, IpcCall *call) {
    fprintf(stderr, "\nipc: %s command %u is not implemented yet (%u bytes of arguments)\n",
            self->type->name, call->cmd, call->in_size);
    kernel_dump_state();
    exit(1);
}

/* ================================================================ named ports */
uint32_t ipc_connect_named_port(const char *name, uint32_t *out_handle) {
    if (strcmp(name, "sm:") != 0) {
        fprintf(stderr, "ipc: no named port '%s'\n", name);
        return R_NOT_FOUND;
    }
    os_lock(&ipc_lock);
    *out_handle = new_session(service_sm_create(), NULL);
    os_unlock(&ipc_lock);
    return *out_handle ? R_SUCCESS : R_OUT_OF_RANGE;
}

/* ================================================================ messages */
static uint32_t rd32(const uint8_t *p) { return le_ld32(p); }
static void wr32(uint8_t *p, uint32_t v) { le_st32(p, v); }

/* Control messages: commands to the session itself, not to the service */
static void control(Session *s, IpcCall *call) {
    switch (call->cmd) {
    case 0:                                   /* ConvertCurrentObjectToDomain -> object id */
        if (!s->domain) {
            s->domain = calloc(1, sizeof *s->domain);
            if (!s->domain) exit(1);
            s->domain->refs = 1;
            s->domain->objs[1] = s->root;
            obj_ref(s->root);
        }
        ipc_out32(call, 1);
        break;
    case 1: {                                 /* CopyFromCurrentDomain(id) -> session handle */
        uint32_t id = ipc_in32(call, 0);
        if (!s->domain || id == 0 || id >= MAX_DOMAIN_OBJECTS || !s->domain->objs[id]) {
            call->result = R_NOT_FOUND;
            break;
        }
        ipc_out_handle(call, new_session(s->domain->objs[id], NULL), 1);
        break;
    }
    case 2: case 4:                           /* CloneCurrentObject(Ex) -> session handle */
        ipc_out_handle(call, new_session(s->root, s->domain), 1);   /* a domain stays a domain */
        break;
    case 3:                                   /* QueryPointerBufferSize -> u16 */
        ipc_out32(call, 0x8000);
        break;
    default:
        fprintf(stderr, "ipc: control command %u not implemented\n", call->cmd);
        exit(1);
    }
}

/* (ZLAU) the request being answered, for the freeze report */
static const char *volatile now_name;
static volatile uint32_t now_cmd, now_thread;
static volatile uint64_t now_since;
static size_t now_away(char *s, size_t size);
void ipc_now(char *s, size_t size) {
    size_t used = now_away(s, size);
    s += used; size -= used;
    if (!now_since) snprintf(s, size, "requests: none; the last: %s cmd %u by game %u", now_name ? now_name : "-", (unsigned)now_cmd, (unsigned)now_thread);
    else snprintf(s, size, "REQUEST NOT ANSWERED: %s cmd %u by game %u, for %u ms", now_name ? now_name : "-", (unsigned)now_cmd, (unsigned)now_thread, (unsigned)((os_now_ns() - now_since) / 1000000));
}

/* (ZLAU) One lock for all requests also kept the game's sound waiting while another thread read from the card or saved: 0.3 to 1.3 s for each save on the console,
 * and no sound could start or stop in that time. So the slow ones let go of it meanwhile. ZLAU_FILES_APART=0: as before. */
static const char *volatile away_name;
static volatile uint32_t away_cmd, away_thread, away_count;
static volatile uint64_t away_since;
bool ipc_let_go(void) {
    static int on = -1;
    if (on < 0) on = !getenv("ZLAU_FILES_APART") || atoi(getenv("ZLAU_FILES_APART"));
    if (!on) return false;
    away_name = now_name; away_cmd = now_cmd; away_thread = now_thread;
    if (away_count++ == 0) away_since = os_now_ns();
    now_since = 0;
    os_unlock(&ipc_lock);
    return true;
}
void ipc_take_back(bool gone) {
    if (!gone) return;
    os_lock(&ipc_lock);
    now_since = os_now_ns();
    if (--away_count == 0) away_since = 0;
}

static uint32_t send_locked(CPU *c, uint32_t handle, uint64_t msg_addr) {
    KHandle *h = khandle_get(handle);
    if (!h || h->type != KOBJ_SESSION) return R_INVALID_HANDLE;
    Session *s = h->obj;
    if (msg_addr > guest_mem_size - 0x100) return R_INVALID_ADDRESS;
    uint8_t *msg = guest_mem + msg_addr;

    /* ---- read the request ---- */
    KThread *thread = kthread_current();
    if (!thread->ipc && !(thread->ipc = malloc(sizeof(IpcCall)))) exit(1);
    IpcCall *cp = thread->ipc;
#define call (*cp)
    memset(&call, 0, sizeof call);
    call.cpu = c;
    uint32_t w0 = rd32(msg), w1 = rd32(msg + 4);
    uint32_t type = w0 & 0xFFFF;
    int nx = (w0 >> 16) & 15, na = (w0 >> 20) & 15, nb = (w0 >> 24) & 15, nw = (w0 >> 28) & 15;
    uint32_t raw_words = w1 & 0x3FF, c_mode = (w1 >> 10) & 15;
    uint32_t off = 8;

    if (type == MSG_CLOSE) return R_SUCCESS;   /* the game closes the handle right after */

    if (w1 >> 31) {                            /* are there handles? */
        uint32_t hd = rd32(msg + off);
        off += 4;
        call.n_copy = (hd >> 1) & 15;
        call.n_move = (hd >> 5) & 15;
        if (hd & 1) { call.pid = 0x51; off += 8; }   /* the kernel fills in the real process number: ours */
        if (call.n_copy > IPC_MAX_HANDLES || call.n_move > IPC_MAX_HANDLES) return R_OUT_OF_RANGE;
        for (int k = 0; k < call.n_copy; k++, off += 4) call.copy_handles[k] = rd32(msg + off);
        for (int k = 0; k < call.n_move; k++, off += 4) call.move_handles[k] = rd32(msg + off);
    }
    if (nx > IPC_MAX_BUFS || na > IPC_MAX_BUFS || nb > IPC_MAX_BUFS) return R_OUT_OF_RANGE;
    for (int k = 0; k < nx; k++, off += 8) {
        uint32_t d0 = rd32(msg + off), d1 = rd32(msg + off + 4);
        call.x[k].addr = d1 | ((uint64_t)((d0 >> 12) & 15) << 32) | ((uint64_t)((d0 >> 6) & 7) << 36);
        call.x[k].size = d0 >> 16;
    }
    IpcBuffer *abw[3] = { call.a, call.b, NULL };
    int counts[3] = { na, nb, nw };
    for (int t = 0; t < 3; t++) {
        for (int k = 0; k < counts[t]; k++, off += 12) {
            uint32_t d0 = rd32(msg + off), d1 = rd32(msg + off + 4), d2 = rd32(msg + off + 8);
            IpcBuffer b = { d1 | ((uint64_t)(d2 >> 28) << 32) | ((uint64_t)((d2 >> 2) & 7) << 36),
                            d0 | ((uint64_t)((d2 >> 24) & 15) << 32) };
            if (abw[t]) abw[t][k] = b;
            else { fprintf(stderr, "ipc: W (exchange) buffers not supported\n"); exit(1); }
        }
    }
    call.n_x = nx; call.n_a = na; call.n_b = nb;

    uint32_t raw_start = off;
    uint32_t payload = (off + 15) & ~15u;
    uint32_t c_off = raw_start + raw_words * 4;
    int nc = c_mode > 2 ? (int)c_mode - 2 : c_mode == 2 ? 1 : 0;
    if (nc > IPC_MAX_BUFS || c_off + nc * 8 > 0x100) return R_OUT_OF_RANGE;
    for (int k = 0; k < nc; k++) {
        uint32_t d0 = rd32(msg + c_off + 8 * k), d1 = rd32(msg + c_off + 8 * k + 4);
        call.c[k].addr = d0 | ((uint64_t)(d1 & 0xFFFF) << 32);
        call.c[k].size = d1 >> 16;
    }
    call.n_c = nc;

    /* ---- which object, which command ---- */
    ServiceObject *target = s->root;
    int is_request = type == MSG_REQUEST || type == MSG_REQUEST_CTX;
    if (!is_request && type != MSG_CONTROL && type != MSG_CONTROL_CTX) {
        fprintf(stderr, "ipc: message type %u not supported\n", type);
        exit(1);
    }
    uint32_t cmif = payload;
    if (is_request && s->domain) {
        uint8_t dcmd = msg[payload], n_in = msg[payload + 1];
        uint16_t dsize = le_ld16(msg + payload + 2);
        uint32_t id = rd32(msg + payload + 4);
        if (id == 0 || id >= MAX_DOMAIN_OBJECTS || !s->domain->objs[id]) {
            fprintf(stderr, "ipc: domain object %u does not exist\n", id);
            return R_INVALID_HANDLE;
        }
        if (dcmd == 2) {                       /* CloseVirtualHandle: drop the object */
            obj_unref(s->domain->objs[id]);
            s->domain->objs[id] = NULL;
            call.result = R_SUCCESS;
            goto reply;
        }
        target = s->domain->objs[id];
        call.in_domain = 1;
        cmif = payload + 0x10;
        for (int k = 0; k < n_in && k < IPC_MAX_HANDLES; k++) {
            uint32_t oid = rd32(msg + cmif + dsize + 4 * k);
            call.in_objects[k] = oid < MAX_DOMAIN_OBJECTS ? s->domain->objs[oid] : NULL;
            call.n_in_objects++;
        }
    }
    if (rd32(msg + cmif) != SFCI) {
        fprintf(stderr, "ipc: request to %s has no SFCI header (message format not understood)\n",
                target->type->name);
        kernel_dump_state();
        exit(1);
    }
    call.cmd = rd32(msg + cmif + 8);
    call.in = msg + cmif + 16;
    uint32_t end = raw_start + raw_words * 4;
    call.in_size = end > cmif + 16 ? end - (cmif + 16) : 0;

    if (ipc_trace)
        fprintf(stderr, "ipc: %s%s cmd %u\n", type >= MSG_CONTROL && !is_request ? "control " : "",
                is_request ? target->type->name : "", call.cmd);
    now_name = is_request ? target->type->name : "control"; now_cmd = call.cmd;
    if (is_request) target->type->dispatch(target, &call);
    else control(s, &call);

    /* ---- write the reply over the request ---- */
reply:;
    uint8_t buf[0x100];
    memset(buf, 0, sizeof buf);
    off = 8;
    int has_handles = call.n_out_copy || call.n_out_move;
    if (has_handles) {
        wr32(buf + off, (uint32_t)(call.n_out_copy << 1 | call.n_out_move << 5));
        off += 4;
        for (int k = 0; k < call.n_out_copy; k++, off += 4) wr32(buf + off, call.out_copy[k]);
        for (int k = 0; k < call.n_out_move; k++, off += 4) wr32(buf + off, call.out_move[k]);
    }
    uint32_t p = (off + 15) & ~15u;
    if (call.in_domain || (s->domain && is_request)) {
        wr32(buf + p, (uint32_t)call.n_out_objects);   /* domain reply header */
        p += 16;
    }
    wr32(buf + p, SFCO);
    wr32(buf + p + 8, call.result);
    p += 16;
    if (p + call.out_size + 4 * call.n_out_objects > sizeof buf) { fprintf(stderr, "ipc: reply too big\n"); exit(1); }
    memcpy(buf + p, call.out, call.out_size);
    p += call.out_size;
    for (int k = 0; k < call.n_out_objects; k++, p += 4)
        wr32(buf + p, (uint32_t)domain_add(s->domain, call.out_objects[k]));
    wr32(buf, 0);
    /* the length counts from the end of the handles: the bytes that fill up to a multiple of 16, then the data */
    wr32(buf + 4, (p - off + 3) / 4 | (has_handles ? 1u << 31 : 0));
    memcpy(msg, buf, sizeof buf);
    return R_SUCCESS;
#undef call
}

static size_t now_away(char *s, size_t size) {
    uint64_t since = away_since;
    if (!since) return 0;
    int n = snprintf(s, size, "files: %u at work for %u ms, the last: %s cmd %u by game %u; ", (unsigned)away_count, (unsigned)((os_now_ns() - since) / 1000000), away_name ? away_name : "-", (unsigned)away_cmd, (unsigned)away_thread);
    return n < 0 ? 0 : (size_t)n < size ? (size_t)n : size - 1;
}

/* ZLAU_TEST_HOLD=ms,picture,picture...: at these pictures a request that takes so long, as an automatic save does on the console while the game goes on */
static void *test_hold(void *what) {
    char *s = what;
    int ms = atoi(s);
    while ((s = strchr(s, ',')) != NULL) {
        uint64_t at = (uint64_t)atoi(++s);
        while (nvn_frame_count() < at) os_sleep_ns(5000000);
        os_lock(&ipc_lock);
        bool gone = ipc_let_go();
        os_sleep_ns(ms * 1000000ll);
        ipc_take_back(gone);
        os_unlock(&ipc_lock);
        printf("test: a request of %d ms at picture %u%s\n", ms, (unsigned)at, gone ? ", the others went on" : ", the others waited");
    }
    return NULL;
}

uint32_t ipc_send_sync_request(CPU *c, uint32_t handle, uint64_t msg_addr) {
    static int asked;
    if (!asked) { asked = 1; if (getenv("ZLAU_TEST_HOLD")) os_thread_start(test_hold, getenv("ZLAU_TEST_HOLD"), 32 << 10, 40, 0, "test: hold"); }
    os_lock(&ipc_lock);
    KThread *t = kthread_current();
    now_thread = t ? (uint32_t)t->id : 0; now_name = NULL; now_cmd = 0;
    now_since = os_now_ns();
    uint32_t r = send_locked(c, handle, msg_addr);
    now_since = 0;
    os_unlock(&ipc_lock);
    return r;
}
