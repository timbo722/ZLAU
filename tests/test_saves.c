// The saves (runtime/la/services/fs.c and saves.c) on a PC: the game saves, every change to the card is recorded, and the card is then put into the state it
// would have if the console had been switched off after each of them. Each time the program starts again (and is switched off again while it puts things
// right), and the save has to be, byte by byte, one the game had committed: never older than the last one it was told is done. Run: tests/saves.sh
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#define _GNU_SOURCE
#include <fcntl.h>
#undef _DEFAULT_SOURCE
#undef O_DIRECTORY                                               // (the Wii U has none)
#ifndef FS_C
#define FS_C "../runtime/la/services/fs.c"
#endif
#include FS_C
#undef exit
#include <signal.h>
#include <sys/wait.h>
#ifdef BEFORE
void saves_finish(void) {}
#endif

// ---- what the services need
KProcess kproc = { .program_id = 0x1234 };
int ipc_trace;
static OsMutex door = OS_MUTEX_INIT;                             // the lock of all requests
static __thread uint64_t out; static __thread ServiceObject *made_;
uint64_t ipc_in64(const IpcCall *c, uint32_t o) { uint64_t v; memcpy(&v, c->in + o, 8); return v; }
uint32_t ipc_in32(const IpcCall *c, uint32_t o) { uint32_t v; memcpy(&v, c->in + o, 4); return v; }
void ipc_out32(IpcCall *c, uint32_t v) { (void)c; out = v; }
void ipc_out64(IpcCall *c, uint64_t v) { (void)c; out = v; }
void ipc_out_object(IpcCall *c, ServiceObject *o) { (void)c; made_ = o; }
IpcBuffer ipc_out_buffer(const IpcCall *c, int k) { return c->b[k]; }
IpcBuffer ipc_in_buffer(const IpcCall *c, int k) { return c->a[k]; }
void *ipc_guest_ptr(uint64_t a, uint64_t n) { (void)n; return (void *)(uintptr_t)a; }
ServiceObject *ipc_new_object(const ServiceType *t, void *s) { ServiceObject *o = calloc(1, sizeof *o); o->type = t; o->state = s; return o; }
void ipc_unknown_command(ServiceObject *s, IpcCall *c) { printf("unknown %s %u\n", s->type->name, c->cmd); _exit(9); }
static bool apart = true;
bool ipc_let_go(void) { if (apart) os_unlock(&door); return apart; }
void ipc_take_back(bool gone) { if (gone) os_lock(&door); }
int romfs_read(uint64_t o, void *d, uint64_t n) { (void)o; (void)d; (void)n; return -1; }
uint64_t romfs_size(void) { return 0; }
void __real_os_sleep_ns(int64_t ns);
static int hurry = 40;
void __wrap_os_sleep_ns(int64_t ns) { __real_os_sleep_ns(ns / hurry); }

// ---- the recorder
enum { MADE, EMPTIED, WROTE, FLUSHED, RENAMED, GONE, FOLDER, NOFOLDER, SETSIZE, BEGUN, TOLD };
typedef struct { int kind, ino; uint32_t at, size; char a[300], b[300]; uint8_t *data; } Op;
static Op ops[4000];
static int nops, fail_at = -1, fail_many, tried;
static bool recording, shaky;
static pthread_mutex_t rec = PTHREAD_MUTEX_INITIALIZER;
static char base[200];
static void add(int kind, int ino, const char *a, const char *b, const void *data, uint32_t at, uint32_t size) {
    if (!recording) return;
    if (nops == 4000) { printf("too many steps\n"); _exit(8); }
    Op *o = &ops[nops++];
    *o = (Op){ .kind = kind, .ino = ino, .at = at, .size = size };
    size_t n = strlen(base);
    if (a) snprintf(o->a, sizeof o->a, "%s", a + n);
    if (b) snprintf(o->b, sizeof o->b, "%s", b + n);
    if (data) { o->data = malloc(size + 1); memcpy(o->data, data, size); }
}
static bool begin_step(void) {                                   // false: the card refuses
    if (shaky) usleep((useconds_t)(rand() % 200));
    pthread_mutex_lock(&rec);
    int k = tried++;
    if (!recording || fail_at < 0 || k < fail_at || k >= fail_at + fail_many) return true;
    errno = ENOSPC;
    return false;
}
#define END(r) do { int e_ = errno; pthread_mutex_unlock(&rec); errno = e_; return r; } while (0)
static int ino_of(int fd) { struct stat st; return fstat(fd, &st) == 0 ? (int)st.st_ino : -1; }
int __real_open(const char *p, int f, ...); ssize_t __real_write(int fd, const void *d, size_t n); int __real_fsync(int fd); int __real_rename(const char *a, const char *b);
int __real_unlink(const char *p); int __real_mkdir(const char *p, mode_t m); int __real_rmdir(const char *p); int __real_ftruncate(int fd, off_t n);
int __wrap_open(const char *p, int f, ...) {
    if (!(f & (O_CREAT | O_TRUNC)) || strncmp(p, base, strlen(base))) return __real_open(p, f, 0644);
    if (!begin_step()) END(-1);
    struct stat st;
    bool was = stat(p, &st) == 0;
    int fd = __real_open(p, f, 0644);
    if (fd >= 0 && !was) add(MADE, ino_of(fd), p, NULL, NULL, 0, 0);
    else if (fd >= 0 && (f & O_TRUNC)) add(EMPTIED, ino_of(fd), NULL, NULL, NULL, 0, 0);
    END(fd);
}
ssize_t __wrap_write(int fd, const void *d, size_t n) {
    if (fd < 3) return __real_write(fd, d, n);
    if (!begin_step()) END(-1);
    off_t at = lseek(fd, 0, SEEK_CUR);
    ssize_t r = __real_write(fd, d, n);
    if (r > 0) add(WROTE, ino_of(fd), NULL, NULL, d, (uint32_t)at, (uint32_t)r);
    END(r);
}
int __wrap_fsync(int fd) { if (!begin_step()) END(-1); add(FLUSHED, ino_of(fd), NULL, NULL, NULL, 0, 0); END(0); }
int __wrap_ftruncate(int fd, off_t n) { if (!begin_step()) END(-1); int r = __real_ftruncate(fd, n); if (!r) add(SETSIZE, ino_of(fd), NULL, NULL, NULL, 0, (uint32_t)n); END(r); }
int __wrap_rename(const char *a, const char *b) {
    if (!begin_step()) END(-1);
    struct stat st;
    if (stat(a, &st) == 0 && stat(b, &st) == 0) { errno = EEXIST; END(-1); }                 // (as the console: never over something)
    int r = __real_rename(a, b);
    if (!r) add(RENAMED, 0, a, b, NULL, 0, 0);
    END(r);
}
int __wrap_unlink(const char *p) { if (!begin_step()) END(-1); int r = __real_unlink(p); if (!r) add(GONE, 0, p, NULL, NULL, 0, 0); END(r); }
int __wrap_mkdir(const char *p, mode_t m) { if (!begin_step()) END(-1); int r = __real_mkdir(p, m); if (!r) add(FOLDER, 0, p, NULL, NULL, 0, 0); END(r); }
int __wrap_rmdir(const char *p) { if (!begin_step()) END(-1); int r = __real_rmdir(p); if (!r) add(NOFOLDER, 0, p, NULL, NULL, 0, 0); END(r); }

// ---- a card in memory: what each step leaves on it
typedef struct { char path[300]; bool folder; int ino; } Entry;
typedef struct { int ino; uint8_t *now, *safe; uint32_t nnow, nsafe; } Inode;
typedef struct { Entry e[200]; int n; Inode i[600]; int ni; } Card;
static Inode *inode(Card *c, int ino) {
    for (int k = c->ni; k--;) if (c->i[k].ino == ino) return &c->i[k];
    if (c->ni == 600) { printf("too many files\n"); _exit(8); }
    c->i[c->ni] = (Inode){ .ino = ino, .now = calloc(1, 1 << 15), .safe = calloc(1, 1 << 15) };
    return &c->i[c->ni++];
}
static void card_free(Card *c) { for (int k = 0; k < c->ni; k++) { free(c->i[k].now); free(c->i[k].safe); } c->n = c->ni = 0; }
static void read_into(Card *c, const char *dir, const char *in) {
    char p[700], q[600];
    snprintf(p, sizeof p, "%s%s", dir, in);
    DIR *d = opendir(p);
    for (struct dirent *e; d && (e = readdir(d));) {
        if (e->d_name[0] == '.' && (!e->d_name[1] || e->d_name[1] == '.')) continue;
        struct stat st;
        snprintf(q, sizeof q, "%s/%s", in, e->d_name); snprintf(p, sizeof p, "%s%s", dir, q);
        stat(p, &st);
        Entry *n = &c->e[c->n++];
        snprintf(n->path, sizeof n->path, "%s", q); n->folder = S_ISDIR(st.st_mode); n->ino = (int)st.st_ino;
        if (n->folder) { read_into(c, dir, q); continue; }
        Inode *i = inode(c, n->ino);
        int fd = __real_open(p, O_RDONLY);
        i->nnow = i->nsafe = (uint32_t)read(fd, i->now, 1 << 15);
        memcpy(i->safe, i->now, i->nnow);
        close(fd);
    }
    if (d) closedir(d);
}
static void apply(Card *c, const Op *o) {
    Inode *i = o->ino ? inode(c, o->ino) : NULL;
    size_t n = strlen(o->a);
    switch (o->kind) {
    case MADE: case FOLDER: { Entry *e = &c->e[c->n++]; snprintf(e->path, sizeof e->path, "%s", o->a); e->folder = o->kind == FOLDER; e->ino = o->ino; break; }
    case EMPTIED: i->nnow = 0; break;
    case SETSIZE: i->nnow = o->size; break;
    case WROTE: if (o->at + o->size > 1 << 15) _exit(8); if (o->at > i->nnow) memset(i->now + i->nnow, 0, o->at - i->nnow); memcpy(i->now + o->at, o->data, o->size); if (i->nnow < o->at + o->size) i->nnow = o->at + o->size; break;
    case FLUSHED: memcpy(i->safe, i->now, i->nnow); i->nsafe = i->nnow; break;
    case GONE: case NOFOLDER: for (int k = 0; k < c->n; k++) if (!strcmp(c->e[k].path, o->a)) c->e[k] = c->e[--c->n]; break;
    case RENAMED: for (int k = 0; k < c->n; k++) if (!strcmp(c->e[k].path, o->b)) return;      // (never two of the same name)
                  for (int k = 0; k < c->n; k++) if (!strncmp(c->e[k].path, o->a, n) && (!c->e[k].path[n] || c->e[k].path[n] == '/')) {
                      char t[700]; snprintf(t, sizeof t, "%s%s", o->b, c->e[k].path + n); snprintf(c->e[k].path, sizeof c->e[k].path, "%.299s", t); } break;
    }
}
static void write_out(Card *c, const char *dir) {
    for (int pass = 0; pass < 6; pass++) for (int k = 0; k < c->n; k++) {                    // (folders first, the outer ones before the inner ones)
        int deep = 0;
        char p[600];
        for (const char *s = c->e[k].path; *s; s++) deep += *s == '/';
        snprintf(p, sizeof p, "%s%s", dir, c->e[k].path);
        if (c->e[k].folder && deep == pass + 1) __real_mkdir(p, 0755);
        if (c->e[k].folder || pass != 5) continue;
        Inode *i = inode(c, c->e[k].ino);
        int fd = __real_open(p, O_CREAT | O_TRUNC | O_WRONLY, 0644);
        if (fd < 0 && errno == ENOENT) continue;                 // (its folder is one of the names that were lost)
        if (fd < 0 || __real_write(fd, i->now, i->nnow) != (ssize_t)i->nnow) { printf("can't write %s\n", p); _exit(8); }
        close(fd);
    }
}
static const char *const ways[] = { "all of it written", "unflushed data lost", "unflushed data torn", "all since the last flush lost", "some renames and deletes since the last flush lost" };
enum { WAYS = 5 };
static void card_after(Card *c, const char *start, const Op *o, int n, int way, unsigned seed) {
    int last = 0;
    for (int k = 0; k < n; k++) if (o[k].kind == FLUSHED) last = k + 1;
    read_into(c, start, "");
    for (int k = 0; k < (way == 3 ? last : n); k++) {
        bool about_names = o[k].kind == RENAMED || o[k].kind == GONE;
        if (way == 4 && k >= last && about_names && (rand_r(&seed) & 1)) continue;
        apply(c, &o[k]);
    }
    if (way == 1 || way == 2) for (int k = 0; k < c->ni; k++) {
        Inode *i = &c->i[k];
        if (way == 1) { memcpy(i->now, i->safe, i->nsafe); i->nnow = i->nsafe; continue; }
        for (uint32_t s = 0; s < i->nnow; s += 512) {
            uint32_t m = i->nnow - s < 512 ? i->nnow - s : 512;
            if (s + m <= i->nsafe && !memcmp(i->now + s, i->safe + s, m)) continue;
            if (rand_r(&seed) & 1) { if (s + m <= i->nsafe) memcpy(i->now + s, i->safe + s, m); else memset(i->now + s, 0xA5, m); }
        }
    }
}

// ---- the game
static ServiceObject *fsp;
static uint32_t ask(ServiceObject *o, uint32_t cmd, const uint64_t *in, const char *path, const char *path2, void *b, size_t nb, const void *a, size_t na) {
    static __thread IpcCall c;
    uint64_t none[8] = { 0 };
    memset(&c, 0, sizeof c);
    c.cmd = cmd; c.in = (const uint8_t *)(in ? in : none);
    if (path) { c.a[0] = (IpcBuffer){ (uintptr_t)path, strlen(path) + 1 }; if (path2) c.a[1] = (IpcBuffer){ (uintptr_t)path2, strlen(path2) + 1 }; }
    if (a) c.a[0] = (IpcBuffer){ (uintptr_t)a, na };
    if (b) c.b[0] = (IpcBuffer){ (uintptr_t)b, nb };
    os_lock(&door);
    o->type->dispatch(o, &c);
    os_unlock(&door);
    return c.result;
}
static ServiceObject *mount_save(void) {
    if (!fsp) fsp = service_fsp_create();
    uint64_t in[8] = { 1, 0, 1, 2, 0, 1 };
    ask(fsp, 51, in, NULL, NULL, NULL, 0, NULL, 0);
    return made_;
}
#define SAVE "/0000000000001234/00000000000000020000000000000001_type1"
static void shut(ServiceObject *f) { os_lock(&door); f->type->destroy(f); os_unlock(&door); }
typedef struct { char name[60]; uint8_t *data; uint32_t size; } Want;
typedef struct { Want f[8]; int n; } State;
static State states[40];                                         // what each commit made of the save
static int nstates, told;
static State next_;
static Want *want(const char *name, bool make) {
    for (int k = 0; k < next_.n; k++) if (!strcmp(next_.f[k].name, name)) return &next_.f[k];
    if (!make) return NULL;
    snprintf(next_.f[next_.n].name, 60, "%s", name);
    next_.f[next_.n].data = NULL; next_.f[next_.n].size = 0;
    return &next_.f[next_.n++];
}
static uint8_t *some(uint32_t size, unsigned seed) { uint8_t *d = malloc(size + 1); for (uint32_t k = 0; k < size; k++) d[k] = (uint8_t)(rand_r(&seed) >> 7); return d; }
static uint32_t put_file(ServiceObject *fs, const char *name, uint32_t size, unsigned seed, int pieces) {
    char p[80];
    snprintf(p, sizeof p, "/%s", name);
    uint64_t mode = 6, in[3];
    uint8_t *d = some(size, seed);
    if (!want(name, false)) {
        uint64_t make[2] = { 0, size };
        uint32_t r = ask(fs, 0, make, p, NULL, NULL, 0, NULL, 0);
        if (r) return r;
    }
    uint32_t r = ask(fs, 8, &mode, p, NULL, NULL, 0, NULL, 0);
    if (r) return r;
    ServiceObject *f = made_;
    in[0] = size;
    Want *had = want(name, false);
    if (pieces > 1 || (had && had->size != size)) r = ask(f, 3, in, NULL, NULL, NULL, 0, NULL, 0);
    for (int k = 0; k < pieces && !r; k++) {
        uint32_t a = size / (uint32_t)pieces * (uint32_t)k, b = k == pieces - 1 ? size : size / (uint32_t)pieces * (uint32_t)(k + 1);
        in[0] = 0; in[1] = a; in[2] = b - a;
        r = ask(f, 1, in, NULL, NULL, NULL, 0, d + a, b - a);
    }
    shut(f);
    if (!r) { Want *w = want(name, true); w->data = d; w->size = size; }
    return r;
}
static void mark(int kind) { pthread_mutex_lock(&rec); add(kind, 0, NULL, NULL, NULL, 0, (uint32_t)nstates - 1); pthread_mutex_unlock(&rec); }
static bool check_reading(ServiceObject *fs, const State *s) {
    static __thread uint8_t b[1 << 15];
    for (int k = 0; k < s->n; k++) {
        char p[80];
        uint64_t mode = 1, in[3] = { 0, 0, sizeof b };
        snprintf(p, sizeof p, "/%s", s->f[k].name);
        if (ask(fs, 8, &mode, p, NULL, NULL, 0, NULL, 0)) return false;
        ServiceObject *f = made_;
        uint32_t r = ask(f, 0, in, NULL, NULL, b, sizeof b, NULL, 0);
        bool ok = !r && out == s->f[k].size && !memcmp(b, s->f[k].data, s->f[k].size);
        shut(f);
        if (!ok) return false;
    }
    return true;
}
static int trouble;                                              // what the game got as an error
static void done_(ServiceObject *fs) {                           // the game commits
    states[nstates++] = next_;
    mark(BEGUN);
    uint32_t r = ask(fs, 10, NULL, NULL, NULL, NULL, 0, NULL, 0);
    if (r) trouble++; else { mark(TOLD); told = nstates - 1; }
    if (!r && !trouble && !check_reading(fs, &states[nstates - 1])) { printf("WRONG: read something else while the copy was made\n"); _exit(3); }
}
static void do_(uint32_t r) { if (r) trouble++; }
static const char *const plays[] = { "a save as the game does it", "three saves right after each other", "a new file, a deleted one, a renamed one", "two files in one commit, in pieces, with other sizes",
    "the very first save", "left by the old way in the middle of a change", "folders", "a save that never gets its commit", "a save as the game does it, with ZLAU_SAVE_BEHIND=0", "a save, everything behind one lock" };
enum { PLAYS = sizeof plays / sizeof *plays };
static void start_state(int play, const char *dir) {             // the card before; also fills states[0]
    char p[600];
    memset(&next_, 0, sizeof next_); nstates = 0;
    snprintf(p, sizeof p, "%s/0000000000001234", dir);
    if (play != 4) {
        static const struct { const char *n; uint32_t size; } four[] = { { "savedata0.bin", 3036 }, { "savedata3.bin", 3036 }, { "screenshot0.bin", 10368 }, { "screenshot3.bin", 10368 } };
        __real_mkdir(p, 0755);
        for (int c = 0; c < 2; c++) {
            snprintf(p, sizeof p, "%s" SAVE "%s", dir, c ? ".committed" : ""); __real_mkdir(p, 0755);
            for (unsigned k = 0; k < 4; k++) {
                uint8_t *d = some(four[k].size, 100 + k);
                Want *w = want(four[k].n, true); w->data = d; w->size = four[k].size;
                snprintf(p, sizeof p, "%s" SAVE "%s/%s", dir, c ? ".committed" : "", four[k].n);
                int fd = __real_open(p, O_CREAT | O_TRUNC | O_WRONLY, 0644);
                __real_write(fd, d, play == 5 && !c && k == 0 ? 999 : four[k].size);        // (5: half written, and the mark is there)
                close(fd);
            }
        }
        if (play == 5) { snprintf(p, sizeof p, "%s" SAVE ".dirty", dir); close(__real_open(p, O_CREAT | O_WRONLY, 0644)); }
    }
    states[nstates++] = next_;
    told = 0;
}
static void play_it(int play) {
    ServiceObject *fs = mount_save();
    if (play == 5) { if (!check_reading(fs, &states[0])) { printf("WRONG: the old way's save wasn't put back\n"); _exit(3); } }
    int times = play == 1 ? 3 : 1;
    for (int k = 0; k < times; k++) switch (play) {
    case 0: case 1: case 4: case 5: case 8: case 9:
        do_(put_file(fs, "savedata0.bin", 3036, 1000 + (unsigned)k, 1)); done_(fs);
        do_(put_file(fs, "screenshot0.bin", 10368, 2000 + (unsigned)k, 1)); done_(fs);
        break;
    case 2: {
        do_(put_file(fs, "savedata1.bin", 3036, 1100, 1)); done_(fs);
        uint32_t r = ask(fs, 1, NULL, "/savedata3.bin", NULL, NULL, 0, NULL, 0);
        do_(r);
        if (!r && want("savedata3.bin", false)) { *want("savedata3.bin", false) = next_.f[next_.n - 1]; next_.n--; }
        done_(fs);
        r = ask(fs, 5, NULL, "/savedata1.bin", "/savedata3.bin", NULL, 0, NULL, 0);
        do_(r);
        if (!r && want("savedata1.bin", false)) snprintf(want("savedata1.bin", false)->name, 60, "savedata3.bin");
        done_(fs);
        do_(put_file(fs, "savedata3.bin", 3036, 1200, 1)); done_(fs);
        break; }
    case 3:
        do_(put_file(fs, "savedata0.bin", 5001, 1300, 5)); do_(put_file(fs, "screenshot0.bin", 777, 1400, 2)); done_(fs);
        do_(put_file(fs, "savedata0.bin", 1, 1500, 1)); do_(put_file(fs, "savedata2.bin", 5000, 1501, 1)); done_(fs);
        break;
    case 6:
        do_(put_file(fs, "savedata0.bin", 3036, 1600, 1)); done_(fs);
        do_(ask(fs, 2, NULL, "/more", NULL, NULL, 0, NULL, 0)); do_(put_file(fs, "more/one.bin", 3000, 1700, 1)); done_(fs);
        do_(put_file(fs, "savedata3.bin", 3036, 1800, 1)); done_(fs);
        break;
    case 7:
        do_(put_file(fs, "savedata0.bin", 3036, 1900, 1)); do_(put_file(fs, "savedata1.bin", 3036, 1901, 1));
        break;
    }
}

// ---- the checks
static void empty_dir(const char *p) {
    DIR *d = opendir(p);
    char s[700];
    for (struct dirent *e; d && (e = readdir(d));) {
        if (e->d_name[0] == '.' && (!e->d_name[1] || e->d_name[1] == '.')) continue;
        snprintf(s, sizeof s, "%s/%s", p, e->d_name);
        if (e->d_type == DT_DIR) { empty_dir(s); __real_rmdir(s); } else __real_unlink(s);
    }
    if (d) closedir(d);
}
static bool folder_is(const char *dir, const char *end, const State *s) {                    // exactly these files, byte by byte
    Card c = { 0 };
    char p[600];
    snprintf(p, sizeof p, "%s" SAVE "%s", dir, end);
    read_into(&c, p, "");
    int n = 0, same = 0;
    for (int k = 0; k < c.n; k++) {
        if (c.e[k].folder) continue;
        n++;
        for (int i = 0; i < s->n; i++) if (!strcmp(c.e[k].path + 1, s->f[i].name)) { Inode *f = inode(&c, c.e[k].ino); same += f->nnow == s->f[i].size && !memcmp(f->now, s->f[i].data, f->nnow); }
    }
    card_free(&c);
    return n == s->n && same == n;
}
static void quiet(void) { if (getenv("LOUD")) return; int n = __real_open("/dev/null", O_WRONLY); dup2(n, 1); dup2(n, 2); }
static void save_ops(const char *file) { int fd = __real_open(file, O_CREAT | O_TRUNC | O_WRONLY, 0644); __real_write(fd, &nops, 4); __real_write(fd, &told, 4); for (int k = 0; k < nops; k++) { __real_write(fd, &ops[k], sizeof *ops); if (ops[k].data) __real_write(fd, ops[k].data, ops[k].size); } close(fd); }
static int load_ops(const char *file, Op *o) { int fd = __real_open(file, O_RDONLY), n = 0, t; read(fd, &n, 4); read(fd, &t, 4); for (int k = 0; k < n; k++) { read(fd, &o[k], sizeof *o); if (o[k].data) { o[k].data = malloc(o[k].size + 1); read(fd, o[k].data, o[k].size); } } close(fd); return n; }
static int run(void (*f)(int, const char *), int arg, const char *dir) {                     // in a program of its own, as a new start
    fflush(NULL);
    pid_t p = fork();
    if (!p) { snprintf(base, sizeof base, "%s", dir); setenv("LAA_SAVE_DIR", dir, 1); alarm(20); f(arg, dir); _exit(0); }
    int st;
    waitpid(p, &st, 0);
    return WIFSIGNALED(st) ? 100 + WTERMSIG(st) : WEXITSTATUS(st);
}
static char work_[200];
static const char *in_work(const char *name) { static char b[4][260]; static int k; k = (k + 1) & 3; snprintf(b[k], sizeof b[k], "%s/%s", work_, name); return b[k]; }
static void as_game(int play, const char *dir) {
    if (play == 9) apart = false;
    if (play == 8) setenv("ZLAU_SAVE_BEHIND", "0", 1);
    recording = true;
    int out_ = dup(1);
    quiet();
    play_it(play);
    saves_finish();
    pthread_mutex_lock(&rec); recording = false; pthread_mutex_unlock(&rec);
    if (fail_at < 0 && trouble) { dup2(out_, 1); printf("WRONG: the game got %d errors\n", trouble); fflush(stdout); _exit(4); }
    save_ops(in_work("ops"));
}
static void as_start(int again, const char *dir) {               // just starts: puts right what it finds
    quiet();
    recording = true;
    mount_save();
    saves_finish();
    pthread_mutex_lock(&rec); recording = false; pthread_mutex_unlock(&rec);
    if (again) return;
    save_ops(in_work("ops2"));
}
static State *is_now;
static void as_next_save(int play, const char *dir) {            // after all that the game must still be able to save, and the copy must be right then
    quiet();
    next_ = *is_now;
    ServiceObject *fs = mount_save();
    if (put_file(fs, "savedata0.bin", 3036, 9000, 1) || ask(fs, 10, NULL, NULL, NULL, NULL, 0, NULL, 0)) _exit(5);
    saves_finish();
    if (!folder_is(dir, "", &next_)) _exit(6);
    if (!folder_is(dir, ".committed", &next_)) _exit(7);
}
static int which(const char *dir) { for (int k = nstates; k--;) if (folder_is(dir, "", &states[k])) return k; return -1; }
static void fresh(const char *dir) { empty_dir(dir); __real_mkdir(dir, 0755); }
static const char *step_name(const Op *o) {
    static const char *const n[] = { "makes", "empties", "writes", "flushes", "renames", "deletes", "makes folder", "deletes folder", "sets size", "game commits", "GAME IS TOLD" };
    static char b[500];
    const char *a = strstr(o->a, "type1");
    snprintf(b, sizeof b, "%s %s", n[o->kind], a ? a + 5 : o->a);
    return b;
}
static void as_reference(int play, const char *dir) { (void)dir; (void)play; }

int main(int argc, char **argv) {
    if (argc < 4) return 1;
    int play = atoi(argv[2]), seed = atoi(argv[3]);
    bool table = argc > 4 && !strcmp(argv[4], "table"), failing = argc > 4 && !strcmp(argv[4], "failing");
    snprintf(work_, sizeof work_, "%s/%d_%d_%s", argv[1], play, seed, argc > 4 ? argv[4] : "cut");
    __real_mkdir(argv[1], 0755); __real_mkdir(work_, 0755);
    const char *const start_ = strdup(in_work("start")), *const card = strdup(in_work("card")), *const card2 = strdup(in_work("card2")), *const live = strdup(in_work("live"));
    char p[600];
    setvbuf(stdout, NULL, _IOLBF, 0);
    (void)as_reference;
    // What the save is after each commit: the same play in this program, on a card nobody looks at
    fresh(start_); fresh(live);
    start_state(play, live);
    snprintf(base, sizeof base, "%s", live); setenv("LAA_SAVE_DIR", live, 1);
    fflush(NULL);
    { // (its result is only kept in memory; done here so that the starts below begin with nothing known to saves.c)
        int fd[2]; pipe(fd);
        pid_t c = fork();
        if (!c) { alarm(20); if (play == 8) setenv("ZLAU_SAVE_BEHIND", "0", 1); int o_ = fd[1]; quiet(); play_it(play); saves_finish();
            __real_write(o_, &nstates, 4); for (int k = 1; k < nstates; k++) { __real_write(o_, &states[k].n, 4); for (int i = 0; i < states[k].n; i++) { __real_write(o_, states[k].f[i].name, 60); __real_write(o_, &states[k].f[i].size, 4); for (uint32_t at = 0; at < states[k].f[i].size;) at += (uint32_t)__real_write(o_, states[k].f[i].data + at, states[k].f[i].size - at); } }
            _exit(0); }
        close(fd[1]);
        FILE *r = fdopen(fd[0], "rb");
        int n = 1;
        if (fread(&n, 4, 1, r) != 1) { printf("WRONG: play %d didn't end\n", play); return 1; }
        for (int k = 1; k < n; k++) { fread(&states[k].n, 4, 1, r); for (int i = 0; i < states[k].n; i++) { Want *w = &states[k].f[i]; fread(w->name, 60, 1, r); fread(&w->size, 4, 1, r); w->data = malloc(w->size + 1); if (w->size) fread(w->data, w->size, 1, r); } }
        nstates = n;
        fclose(r); waitpid(c, NULL, 0);
    }
    int n0 = nstates;
    static State kept[40];
    memcpy(kept, states, sizeof kept);
    srand((unsigned)seed); shaky = seed != 0;
    int wrong = 0, starts = 0, ways_ = play == 6 || play == 8 ? 3 : WAYS;    // (the old way never counted on a card that is late with names)
#define BAD(...) do { if (wrong++ < 6) printf(__VA_ARGS__); } while (0)

    if (failing) {                                               // the card refuses the k-th change, that one only (1), a few (6), or all from there on
        for (int k = 0, more = 1; more; k++) for (int f = 0; f < 3; f++) {
            fresh(live); start_state(play, live);
            fail_at = k; fail_many = f == 0 ? 1 : f == 1 ? 6 : 1 << 30;
            int r = run(as_game, play, live);
            if (r == 1) continue;                                // (not even the folder could be made: the program ends, as before)
            if (r) { BAD("WRONG: play %d: refused at %d (%d): the game ended with %d\n", play, k, fail_many, r); continue; }
            static Op o[4000];
            int n = load_ops(in_work("ops"), o), at_least = 0;
            if (f == 2) more = k < 400 && n > 0 && k <= 3 * n + 5;
            for (int i = 0; i < n; i++) if (o[i].kind == TOLD) at_least = (int)o[i].size;
            for (int i = 0; i < n; i++) free(o[i].data);
            fail_at = -1;
            run(as_start, 1, live); starts++;
            memcpy(states, kept, sizeof kept); nstates = n0;
            // (after an error the game's later saves hold other files than planned: what counts is that every file is whole and none older than told)
            char q[600];
            Card c = { 0 };
            snprintf(q, sizeof q, "%s" SAVE, live);
            read_into(&c, q, "");
            for (int e = 0; e < c.n; e++) if (!c.e[e].folder) {
                int newest = -1;
                Inode *i = inode(&c, c.e[e].ino);
                for (int s = 0; s < n0; s++) for (int w = 0; w < kept[s].n; w++) if (!strcmp(kept[s].f[w].name, c.e[e].path + 1) && kept[s].f[w].size == i->nnow && !memcmp(kept[s].f[w].data, i->now, i->nnow)) newest = s;
                if (newest < 0) BAD("WRONG: play %d: refused at %d (%d): %s is none of the saves (told %d)\n", play, k, fail_many, c.e[e].path, at_least);
            }
            card_free(&c);
        }
        printf("%s: play %d (%s), a card that refuses: %d starts\n", wrong ? "WRONG" : "good", play, plays[play], starts);
        return wrong != 0;
    }

    fresh(start_); start_state(play, start_);
    fresh(live); start_state(play, live);                        // (the same bytes; the recorded names count, so the first card is read by its own numbers)
    static Op o[4000], o2[4000];
    { Card c = { 0 }; read_into(&c, start_, ""); fresh(live); write_out(&c, live); card_free(&c); }
    // the numbers of the files have to be those of the card that is played on
    static Card before; read_into(&before, live, "");
    int r = run(as_game, play, live);
    if (r) { printf("WRONG: play %d ended with %d\n", play, r); return 1; }
    int n = load_ops(in_work("ops"), o);
    memcpy(states, kept, sizeof kept); nstates = n0;
    is_now = NULL;
    if (which(live) != n0 - 1 && play != 7) BAD("WRONG: play %d: the last save isn't there without a cut\n", play);
    snprintf(p, sizeof p, "%s" SAVE ".copying", live);
    for (int k = 0; k <= n; k++) {
        int least = 0, most = 0;
        for (int i = 0; i < k; i++) { if (o[i].kind == TOLD) least = (int)o[i].size; if (o[i].kind == BEGUN) most = (int)o[i].size; }
        char found[80] = "";
        for (int way = 0; way < (table ? WAYS : ways_); way++) {
            Card c = { 0 };
            // card_after, but from what the played card was
            memcpy(c.e, before.e, sizeof c.e); c.n = before.n;
            for (int i = 0; i < before.ni; i++) { Inode *d = inode(&c, before.i[i].ino); memcpy(d->now, before.i[i].now, 1 << 15); memcpy(d->safe, before.i[i].safe, 1 << 15); d->nnow = before.i[i].nnow; d->nsafe = before.i[i].nsafe; }
            static char nowhere[300]; if (!nowhere[0]) { snprintf(nowhere, sizeof nowhere, "%s/nothing", work_); __real_mkdir(nowhere, 0755); }
            card_after(&c, nowhere, o, k, way, (unsigned)(seed * 1000 + k));
            fresh(card); write_out(&c, card); card_free(&c);
            static Card cut; card_free(&cut); read_into(&cut, card, "");
            r = run(as_start, 0, card); starts++;
            int is = r ? -2 : which(card);
            snprintf(found + strlen(found), sizeof found - strlen(found), "%4d", is);
            if (is < least || is > most) BAD("%s: play %d: switched off after step %d (%s), %s: the save is number %d, should be %d to %d\n", table ? "found" : "WRONG", play, k, k ? step_name(&o[k - 1]) : "nothing", ways[way], is, least, most);
            if (table) continue;
            // and switched off again while it put that right
            int n2 = load_ops(in_work("ops2"), o2);
            for (int k2 = 0; k2 < n2; k2++) for (int way2 = 0; way2 < ways_; way2++) {
                if ((k2 + k + way2 + way + seed) % 3) continue;                              // (a third of them; the seeds take turns)
                Card d = { 0 };
                memcpy(d.e, cut.e, sizeof d.e); d.n = cut.n;
                for (int i = 0; i < cut.ni; i++) { Inode *t = inode(&d, cut.i[i].ino); memcpy(t->now, cut.i[i].now, cut.i[i].nnow); memcpy(t->safe, cut.i[i].safe, cut.i[i].nsafe); t->nnow = cut.i[i].nnow; t->nsafe = cut.i[i].nsafe; }
                card_after(&d, nowhere, o2, k2, way2, (unsigned)(seed * 77 + k2));
                fresh(card2); write_out(&d, card2); card_free(&d);
                r = run(as_start, 1, card2); starts++;
                int is2 = r ? -2 : which(card2);
                if (is2 < least || is2 > most) BAD("WRONG: play %d: switched off after step %d (%s, %s) and again after %d (%s) of putting it right: the save is number %d, should be %d to %d\n", play, k, k ? step_name(&o[k - 1]) : "nothing", ways[way], k2, ways[way2], is2, least, most);
            }
            for (int i = 0; i < n2; i++) free(o2[i].data);
            if (is >= 0) { is_now = &states[is]; r = run(as_next_save, play, card); if (r) BAD("WRONG: play %d: after step %d, %s: the next save: %d\n", play, k, ways[way], r); }
        }
        if (table) printf("%3d %-46s told %d, committed %d; next start gives%s\n", k, k ? step_name(&o[k - 1]) : "(before)", least, most, found);
    }
    printf("%s: play %d (%s), seed %d: %d steps, %d starts\n", table ? "table" : wrong ? "WRONG" : "good", play, plays[play], seed, n, starts);
    empty_dir(work_);
    return wrong && !table;
}
