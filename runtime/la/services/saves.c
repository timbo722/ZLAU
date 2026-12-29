// saves.c - see saves.h. The game goes on while the safe copy of its save is written.
//
// On the card, beside the save's folder R:
//   R.committed   the copy: every file as last committed
//   R.journal     what happened, one record after the other, each flushed before anything else goes on: "c name" (this file is about to be changed),
//                 "k" (committed: everything before it counts), "b" (nothing by itself: names changed before it are on the card, too)
//   R.copying     a file of the copy in the making
//
// A file of the save may only be changed when (1) its copy is whole and as last committed, and (2) the journal names it. So, whenever the console is switched off:
//   - the journal names files after its last "k": those may be half written. They are put back from the copy, and their copies are good because of (1).
//   - it names none: the save itself is good. Copies that differ from it were still being made, and are made again.
// A commit is one record, and it counts from the moment it is on the card. The copies of what changed are made afterwards, by a thread. If the game wants to
// change the same file again before its copy is made, it waits.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#define _DEFAULT_SOURCE
#include "saves.h"
#include "posix.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum { NAME = 200, RECORD = 512, TRIES = 5 };    // (a sector of the card for each record: one that fails in the middle can't take an older one with it)
typedef struct File {
    struct File *next;
    char name[NAME];                             // inside the folder, without a / in front
    bool changed;                                // since the last commit
    bool broken;                                 // half written: it couldn't be put back, or the card refused
    volatile bool stale;                         // its copy isn't as last committed
    volatile int tries;                          // that failed, to copy it
} File;
struct Saves {
    char root[512];
    File *volatile files;                        // (only ever added in front)
    volatile bool go;                            // copies may be made. Not before the first change: until then the copy may be the better one of the two
    int log;
    uint32_t run, records;                       // the journal's: the number of this run, how many records
    uint64_t since;                              // the first change after a commit
};
static Saves all[16];
static volatile int nall;
OsMutex saves_lock = OS_MUTEX_INIT;
static OsWaiter *work;

// ---- tests
static int cut_at(void) {
    static int cut = -1;
    if (cut < 0) cut = getenv("ZLAU_TEST_CUT") ? atoi(getenv("ZLAU_TEST_CUT")) : 0;
    return cut;
}
bool saves_halves(void) { return cut_at() != 0; }
void saves_step(const char *what) {
    static int slow = -1;
    static volatile uint32_t n;
    static volatile bool begun;
    int cut = cut_at();
    if (slow < 0) slow = getenv("ZLAU_TEST_STEP") ? atoi(getenv("ZLAU_TEST_STEP")) : 0;
    if (!begun) { if (strncmp(what, "note c", 6) && strcmp(what, "mark")) return; begun = true; }
    if (slow) os_sleep_ns(slow * 1000000ll);
    if (!cut) return;
    int k = (int)os_add(&n, 1) + 1;
    if (k < cut) { printf("test: step %d: %s\n", k, what); return; }
    if (k == cut) printf("test: cut at step %d, before: %s; the program can go\n", k, what);
    for (;;) os_sleep_ns(1000000000);
}

// ---- small things
static const char *join(char *to, const Saves *s, const char *end, const char *name) {      // to: 760 bytes
    snprintf(to, 760, name ? "%s%s/%s" : "%s%s", s->root, end, name);
    return to;
}
bool saves_put(int fd, const void *data, size_t size) {
    size_t half = saves_halves() ? size / 2 : 0;
    if (half) {
        saves_step("write, first half");
        if (write(fd, data, half) != (ssize_t)half) return false;
    }
    saves_step(half ? "write, second half" : "write");
    return write(fd, (const char *)data + half, size - half) == (ssize_t)(size - half);
}
// A whole file. 1: there it is (free it), 0: there is none, -1: it can't be read
static int get(const char *path, void **data, size_t *size) {
    struct stat st;
    *data = NULL; *size = 0;
    if (stat(path, &st) != 0) return errno == ENOENT || errno == ENOTDIR ? 0 : -1;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    size_t n = 0;
    *data = memalign(64, ((size_t)st.st_size + 127) & ~(size_t)63);
    ssize_t k = 1;
    while (*data && n < (size_t)st.st_size && (k = read(fd, (char *)*data + n, (size_t)st.st_size - n)) > 0) n += (size_t)k;
    close(fd);
    if (!*data || n != (size_t)st.st_size) { free(*data); *data = NULL; return -1; }
    *size = n;
    return 1;
}
static bool put_new(const char *path, const void *data, size_t size) {
    saves_step("make a file");
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0) return false;
    bool ok = saves_put(fd, data, size);
    saves_step("flush");
    ok = fsync(fd) == 0 && ok;
    return close(fd) == 0 && ok;
}
static void folders_for(char *path, size_t from) {              // the folders a file is in, from this letter on
    for (char *p = path + from; (p = strchr(p, '/')) != NULL; p++) { *p = 0; mkdir(path, 0755); *p = '/'; }
}
// R's file in one of the folders beside it (or in R itself) becomes this. The old one stays until the new one is whole.
static bool replace(const Saves *s, const char *end, const char *name, const void *data, size_t size, bool there) {
    char path[760], temp[760];
    join(path, s, end, name); join(temp, s, ".copying", NULL);
    if (there && !put_new(temp, data, size)) return false;
    saves_step("delete the old one");
    if (unlink(path) != 0 && errno != ENOENT && errno != ENOTDIR) return false;
    if (!there) return true;
    folders_for(path, strlen(s->root) + strlen(end) + 1);
    saves_step("rename the new one");
    return rename(temp, path) == 0;
}

// ---- the journal
static uint32_t sum(const char *p, size_t n) { uint32_t h = 2166136261u; while (n--) h = (h ^ (uint8_t)*p++) * 16777619u; return h; }
static bool note(Saves *s, char kind, const char *name) {
    static char r[RECORD] __attribute__((aligned(64)));
    char path[760], step[16];
    snprintf(step, sizeof step, "note %c", kind);
    saves_step(step);
    if (s->log < 0) {
        struct stat st;
        join(path, s, ".journal", NULL);
        if (stat(path, &st) != 0) { int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644); if (fd >= 0) close(fd); }
        if ((s->log = open(path, O_RDWR)) < 0) return false;
    }
    memset(r, 0, sizeof r);
    snprintf(r, RECORD - 8, "%08x %08x %c %s", (unsigned)s->run, (unsigned)s->records, kind, name);
    uint32_t h = sum(r, RECORD - 8);
    for (int k = 0; k < 8; k++) r[RECORD - 8 + k] = "0123456789abcdef"[h >> (28 - 4 * k) & 15];
    // (always at its own place: a record that failed is written over by the next)
    if (lseek(s->log, (off_t)s->records * RECORD, SEEK_SET) < 0 || write(s->log, r, RECORD) != RECORD) return false;
    snprintf(step, sizeof step, "flush note %c", kind);
    saves_step(step);
    if (fsync(s->log) != 0) return false;
    s->records++;
    return true;
}
static File *file_of(Saves *s, const char *name) {
    for (File *f = s->files; f; f = f->next) if (!strcmp(f->name, name)) return f;
    File *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    snprintf(f->name, sizeof f->name, "%s", name);
    f->next = s->files;
    s->files = f;
    return f;
}
// What was being changed when the program last ended: marked as changed
static bool read_journal(Saves *s) {
    char path[760];
    char *all_of_it;
    size_t size;
    s->run = 1; s->records = 0;
    int there = get(join(path, s, ".journal", NULL), (void **)&all_of_it, &size);
    if (there < 0) s->run = (uint32_t)time(NULL);                // (more than any run before had)
    if (there <= 0) return there == 0;
    unsigned run = 0, most = 0;
    bool good = true;
    for (uint32_t k = 0; k < size / RECORD; k++) {
        char *r = all_of_it + k * RECORD, kind, end[9] = "";
        unsigned its, number;
        int at = 0;
        memcpy(end, r + RECORD - 8, 8);
        bool whole = strtoul(end, NULL, 16) == sum(r, RECORD - 8) && r[RECORD - 9] == 0 && sscanf(r, "%8x %8x %c%n", &its, &number, &kind, &at) == 3;
        if (whole && its > most) most = its;
        if (k == 0) run = its;
        good = good && whole && its == run && number == k;      // (after the first one that isn't: older runs, or one the card never got whole)
        if (!good) continue;
        s->records = k + 1; s->run = run;
        if (kind == 'k') for (File *f = s->files; f; f = f->next) f->changed = false;
        else if (kind == 'c') { File *f = file_of(s, r + at + 1); if (f) f->changed = true; }
    }
    free(all_of_it);
    if (!s->records) s->run = most + 1;
    return true;
}
static bool settled_names(Saves *s) { return note(s, 'b', ""); }   // a new or changed name isn't flushed by itself: the card may write what comes later first
static void next_run(Saves *s) { if (s->records) { s->run++; s->records = 0; } }     // from the top of the journal again

// ---- the copies
static int same(const char *a, const char *b) {                  // 1: yes, 0: no, -1: one can't be read
    void *x, *y;
    size_t n, m;
    int p = get(a, &x, &n), q = get(b, &y, &m);
    int r = p < 0 || q < 0 ? -1 : p == q && n == m && (!n || !memcmp(x, y, n));
    free(x); free(y);
    return r;
}
static bool copy(Saves *s, File *f) {                            // the save's file to the copy. Nobody changes it meanwhile: it is stale
    char path[760];
    void *data;
    size_t size;
    os_lock(&saves_lock);                                        // (while it is open the game may not open it: the console might refuse that)
    int there = get(join(path, s, "", f->name), &data, &size);
    os_unlock(&saves_lock);
    if (there < 0) { fprintf(stderr, "saves: %s can't be read for its safe copy\n", f->name); return false; }
    mkdir(join(path, s, ".committed", NULL), 0755);
    const char *slow = getenv("ZLAU_TEST_SAVE");                 // each file takes this many ms, at least
    if (slow) os_sleep_ns(atoi(slow) * 1000000ll);
    bool ok = replace(s, ".committed", f->name, data, size, there > 0);
    free(data);
    if (!ok) fprintf(stderr, "saves: the safe copy of %s failed (errno %d)\n", f->name, errno);
    return ok;
}
static void *copier(void *arg) {
    (void)arg;
    for (;;) {
        Saves *s = NULL;
        File *f = NULL;
        os_lock(&saves_lock);
        for (int k = 0; k < nall && !f; k++) {
            s = &all[k];
            if (s->go) for (f = s->files; f && !(f->stale && f->tries < TRIES); f = f->next) {}
        }
        os_unlock(&saves_lock);
        if (!f) { os_wait(work, -1); continue; }
        uint64_t start = os_now_ns();
        bool ok = copy(s, f);
        os_lock(&saves_lock);
        ok = ok && settled_names(s);                             // (else the journal could name it while the card still has the old copy, or none)
        if (ok) { f->tries = 0; f->stale = false; } else f->tries++;
        os_unlock(&saves_lock);
        if (ok) printf("saves: the safe copy of %s took %u ms, beside the game\n", f->name, (unsigned)((os_now_ns() - start) / 1000000));
        else os_sleep_ns(200000000);
    }
    return NULL;
}
static void start_copying(Saves *s) {
    static bool started;
    s->go = true;
    if (!started) started = (work = os_waiter_new()) && os_thread_start(copier, NULL, 64 << 10, 40, 5, "saves") == 0;
    if (started) os_wake(work);
}
static bool wait_for(Saves *s, File *f) {                        // (saves_lock is let go meanwhile)
    if (!f->stale) return true;
    uint64_t start = os_now_ns();
    if (f->tries >= TRIES) f->tries = 0;
    start_copying(s);
    while (f->stale && f->tries < TRIES) { os_unlock(&saves_lock); os_sleep_ns(2000000); os_lock(&saves_lock); }
    printf("saves: %s waited %u ms for its safe copy%s\n", f->name, (unsigned)((os_now_ns() - start) / 1000000), f->stale ? ", which can't be made" : "");
    return !f->stale;
}
bool saves_settle(Saves *s) {
    bool ok = true;
    for (File *f = s->files; f; f = f->next) ok = wait_for(s, f) && ok;
    return ok;
}
void saves_finish(void) {                                        // (no lock: the card may have stopped answering while somebody holds it)
    int left = 0;
    for (int k = 0; k < 400; k++, os_sleep_ns(10000000)) {
        left = 0;
        for (int i = 0; i < nall; i++) if (all[i].go) for (File *f = all[i].files; f; f = f->next) left += f->stale && f->tries < TRIES;
        if (!left) return;
    }
    printf("saves: %d safe copies not made yet; the next start makes them\n", left);
}

// ---- the start
static void look(Saves *s, const char *end, char *name, size_t used) {      // every file in there gets its place in the list; those whose copy differs are stale
    char path[760];
    DIR *d = opendir(join(path, s, end, used ? name : NULL));
    if (!d) return;
    for (struct dirent *e; (e = readdir(d)) != NULL;) {
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        int n = snprintf(name + used, NAME - used, "%s%s", used ? "/" : "", e->d_name);
        if (n < 0 || (size_t)n >= NAME - used) { printf("saves: too long a name: %s\n", e->d_name); continue; }
        if (stat(join(path, s, end, name), &st) == 0 && S_ISDIR(st.st_mode)) look(s, end, name, used + (size_t)n);
        else file_of(s, name);
        name[used] = 0;
    }
    closedir(d);
}
static bool put_back(Saves *s, File *f, long now) {
    char here[760], safe[760], kept[600], to[820];
    join(here, s, "", f->name); join(safe, s, ".committed", f->name);
    if (same(here, safe) == 1) return true;
    void *data;
    size_t size;
    int there = get(safe, &data, &size);
    char temp[760];
    join(temp, s, ".copying", NULL);
    if (there < 0 || (there && !put_new(temp, data, size))) { fprintf(stderr, "saves: couldn't put %s back as last committed\n", here); free(data); return false; }
    free(data);
    snprintf(kept, sizeof kept, "%s.uncommitted-%ld", s->root, now);
    snprintf(to, sizeof to, "%s/%s", kept, f->name);
    saves_step("keep the half-written one");
    mkdir(kept, 0755);
    folders_for(to, strlen(kept) + 1);
    if (rename(here, to) != 0) unlink(here);
    settled_names(s);
    saves_step("rename the new one");
    if (there && rename(temp, here) != 0) { fprintf(stderr, "saves: couldn't put %s back as last committed\n", here); return false; }
    fprintf(stderr, "saves: %s was being changed when the program ended: put back as last committed; what was there is in %s\n", here, kept);
    return true;
}
Saves *saves_open(const char *root) {
    for (int i = 0; i < nall; i++) if (!strcmp(all[i].root, root)) return &all[i];
    if (nall == 16) return NULL;
    uint64_t start = os_now_ns();
    Saves *s = &all[nall];
    snprintf(s->root, sizeof s->root, "%s", root);
    s->log = -1;
    char path[760], name[NAME] = "";
    struct stat st;
    if (!read_journal(s)) fprintf(stderr, "saves: %s.journal can't be read\n", root);
    bool any = false, all_back = true;
    for (File *f = s->files; f; f = f->next) if (f->changed) { any = true; f->broken = !put_back(s, f, (long)time(NULL)); all_back &= !f->broken; }
    if (all_back) {
        if (any && !(settled_names(s) && note(s, 'k', ""))) fprintf(stderr, "saves: the journal can't be written\n");
        for (File *f = s->files; f; f = f->next) f->changed = false;
        next_run(s);
    }                                                            // (else the journal goes on naming it, and its copy is left alone)
    unlink(join(path, s, ".copying", NULL));
    bool copied = stat(join(path, s, ".committed", NULL), &st) == 0;
    look(s, "", name, 0);
    look(s, ".committed", name, 0);
    int differ = 0;
    for (File *f = s->files; f; f = f->next) {
        char safe[760];
        differ += f->stale = !f->changed && same(join(path, s, "", f->name), join(safe, s, ".committed", f->name)) != 1;
    }
    for (File *f = saves_halves() ? s->files : NULL; f; f = f->next) {                       // (a test compares these with what was on the card)
        void *data;
        size_t size;
        int there = get(join(path, s, "", f->name), &data, &size);
        printf("test: begins with %s: %d, %u bytes, %08x\n", f->name, there, (unsigned)size, (unsigned)(there > 0 ? sum(data, size) : 0));
        free(data);
    }
    nall++;
    if (!copied) start_copying(s);                               // (nothing there that could be the better one)
    printf("saves: looked through in %u ms, %d safe copies to be made\n", (unsigned)((os_now_ns() - start) / 1000000), differ);
    return s;
}

// ---- while the game runs (all with saves_lock)
bool saves_change(Saves *s, const char *path) {
    size_t n = strlen(s->root);
    if (strncmp(path, s->root, n) || path[n] != '/' || strlen(path + n + 1) >= NAME) return false;
    File *f = file_of(s, path + n + 1);
    if (!f) return false;
    if (f->changed) return true;
    if (!wait_for(s, f)) return false;
    if (f->changed) return true;                                 // (another thread, while this one waited)
    bool first = true;
    for (File *g = s->files; g; g = g->next) first &= !g->changed;
    if (first && s->records >= 256) next_run(s);
    if (!note(s, 'c', f->name)) { fprintf(stderr, "saves: the journal can't be written: %s stays as it is\n", f->name); return false; }
    if (first) s->since = os_now_ns();
    return f->changed = true;
}
bool saves_ready(Saves *s, const char *path) {
    size_t n = strlen(s->root);
    for (File *f = strncmp(path, s->root, n) || path[n] != '/' ? NULL : s->files; f; f = f->next) if (!strcmp(f->name, path + n + 1)) return wait_for(s, f);
    return true;
}
void saves_spoiled(Saves *s, const char *path, bool yes) {
    size_t n = strlen(s->root);
    for (File *f = strlen(path) > n ? s->files : NULL; f; f = f->next) if (f->changed && !strcmp(f->name, path + n + 1)) f->broken = yes;
}
bool saves_changed(const Saves *s) { for (const File *f = s->files; f; f = f->next) if (f->changed) return true; return false; }
bool saves_renamed(Saves *s) { return settled_names(s); }
bool saves_commit(Saves *s) {
    int n = 0;
    for (File *f = s->files; f; f = f->next) {
        n += f->changed;
        if (f->broken) { fprintf(stderr, "saves: %s is half written: the save doesn't count\n", f->name); return false; }
    }
    if (!n) return true;
    uint64_t start = os_now_ns();
    if (!note(s, 'k', "")) { fprintf(stderr, "saves: the journal can't be written: the save doesn't count\n"); return false; }
    for (File *f = s->files; f; f = f->next) if (f->changed) { f->changed = false; f->tries = 0; f->stale = true; }
    start_copying(s);
    printf("saves: saved: the game wrote for %u ms, the commit took %u ms\n", (unsigned)((start - s->since) / 1000000), (unsigned)((os_now_ns() - start) / 1000000));
    return true;
}
