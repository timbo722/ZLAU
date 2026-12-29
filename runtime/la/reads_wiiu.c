// Where is each core with reading a file? For the freeze report: three times core 0 stopped for good while a game thread was reading. And a thread that
// reads all the time, so that it happens sooner (ZLAU_TEST_READS).
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "main_wiiu.h"
#include "os.h"
#include "nvn/nvn.h"
#include <coreinit/cache.h>
#include <coreinit/core.h>
#include <coreinit/event.h>
#include <coreinit/filesystem_fsa.h>
#include <coreinit/ios.h>
#include <coreinit/mutex.h>
#include <coreinit/semaphore.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <fcntl.h>
#include <malloc.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// The last 8 of each core: a thread may wait in one while another starts one.
typedef struct { const OSThread *t; void *to; uint32_t size, file, began, took; int32_t result; } Read;
static volatile Read reads[3][8];
static volatile uint32_t count[3];
FSError __real_FSAReadFile(FSAClientHandle c, void *to, uint32_t size, uint32_t n, FSAFileHandle f, uint32_t flags);

// All files are read by one thread, in pieces, into memory of its own; whoever asked copies it from there. Read straight to where the game wants it, on
// whatever core asks, the console froze every few minutes: core 0 stopped for good just as a read began (tests 98 and 103: the same 866688 bytes of music,
// to the same place, which another core may still be playing from). ZLAU_READS=direct: as it was; 0 to 2: that thread's core.
enum { PIECE = 128 << 10 };
static uint8_t piece[PIECE] __attribute__((aligned(256)));
static struct { FSAClientHandle c; uint32_t n; FSAFileHandle f; uint32_t flags; FSError e; } job;
static OSMutex turn;
static OSEvent asked, answered;
static volatile bool one_reader;
// How far is the reader? For when its core stops: 1 it was asked (by another core), 2 it runs, 3 the console has answered, 4 it has told
static volatile struct { uint32_t step, at[5], n; } far;
static inline void got_to(uint32_t step) { far.at[step] = OSGetTick(); far.step = step; }
// Aroma puts functions of its own before the console's for files (they can send a program to other files, which we don't need): each takes memory from a store
// that Aroma's parts share, on all three cores, wakes another thread and waits for it. In the freezes looked into (tests 98, 103, 149) the core that stopped was
// taking that memory. So we go past them (ZLAU_OWN_FILES=0: not), the requests straight to the console's file system, in memory of our own, for the files on the card.
#define ON_CARD "/vol/external01/"
typedef struct { uint8_t request[0x580], response[0x300]; IOSVec vec[4]; } __attribute__((aligned(64))) Ask;      // laid out as the console's own (Cemu counts on it); 0x520 and 0x293 bytes are used
static bool own_files;
static Ask read_ask, slots[8];                                   // the reading has one thread; everything else takes a free slot, so that nobody waits for another's write
static volatile uint32_t taken[8];
static OSSemaphore free_slots;
static OSMutex table;                                            // for ours[] alone, never held during a request
static volatile struct { uint32_t n, most, wait; } small_steps[32];                 // by command: how many, the longest, the longest wait for a slot (us)
static Ask *take(void) {
    uint32_t from = OSGetTick();
    OSWaitSemaphore(&free_slots);
    for (int k = 0;; k = (k + 1) & 7)
        if (!os_swap(&taken[k], 1)) {
            uint32_t us = (uint32_t)OSTicksToMicroseconds(OSGetTick() - from);
            if (us > small_steps[0].wait) small_steps[0].wait = us;
            memset(slots[k].request, 0, sizeof slots[k].request);
            return &slots[k];
        }
}
static void give(Ask *a) { os_swap(&taken[a - slots], 0); OSSignalSemaphore(&free_slots); }
static volatile FSAFileHandle ours[64];                          // opened this way; files that Aroma opened stay with Aroma
static bool is_ours(FSAFileHandle f) {
    if (own_files && f) for (int k = 0; k < 64; k++) if (ours[k] == f) return true;
    return false;
}
static void took(FSACommand command, uint32_t from) {
    uint32_t us = (uint32_t)OSTicksToMicroseconds(OSGetTick() - from);
    os_add(&small_steps[command & 31].n, 1);
    if (us > small_steps[command & 31].most) small_steps[command & 31].most = us;
}
static FSError ask_for(Ask *a, FSAClientHandle c, FSACommand command) {
    uint32_t from = OSGetTick();
    FSError e = (FSError)IOS_Ioctl((IOSHandle)c, command, a->request, 0x520, a->response, 0x293);
    took(command, from);
    return e;
}
#define REQUEST(a) ((FSARequest *)(a)->request)
#define RESPONSE(a) ((FSAResponse *)(a)->response)
static FSError move(Ask *a, FSAClientHandle c, FSACommand command, void *at, uint32_t size, uint32_t n, FSAFileHandle f, uint32_t flags) {
    memset(a->request, 0, sizeof a->request);
    FSARequestReadFile *r = &REQUEST(a)->readFile;               // (the request to write looks the same)
    r->buffer = at; r->size = size; r->count = n; r->handle = f; r->readFlags = (FSAReadFlag)(flags & ~1u);
    int put = command == FSA_COMMAND_WRITE_FILE;
    a->vec[0].vaddr = a->request; a->vec[0].len = 0x520;
    a->vec[1].vaddr = at; a->vec[1].len = size * n;
    a->vec[2].vaddr = a->response; a->vec[2].len = 0x293;
    uint32_t from = OSGetTick();
    FSError e = (FSError)IOS_Ioctlv((IOSHandle)c, command, put ? 2 : 1, put ? 1 : 2, a->vec);
    took(command, from);
    return e;
}
FSError __real_FSAOpenFileEx(FSAClientHandle c, const char *path, const char *mode, FSMode create, FSOpenFileFlags flags, uint32_t size, FSAFileHandle *f);
FSError __wrap_FSAOpenFileEx(FSAClientHandle c, const char *path, const char *mode, FSMode create, FSOpenFileFlags flags, uint32_t size, FSAFileHandle *f) {
    if (!own_files || strncmp(path, ON_CARD, sizeof ON_CARD - 1) || strlen(path) > FS_MAX_PATH) return __real_FSAOpenFileEx(c, path, mode, create, flags, size, f);
    Ask *a = take();
    FSARequestOpenFile *r = &REQUEST(a)->openFile;
    strcpy(r->path, path);
    strncpy(r->mode, mode, sizeof r->mode - 1);
    r->unk0x290 = create; r->unk0x294 = flags; r->unk0x298 = size;
    int k = 0;
    FSError e = ask_for(a, c, FSA_COMMAND_OPEN_FILE);
    if (e >= 0) {
        *f = RESPONSE(a)->openFile.handle;
        OSLockMutex(&table);
        while (k < 64 && ours[k]) k++;
        if (k < 64) ours[k] = *f;
        OSUnlockMutex(&table);
        if (k == 64) printf("files: more than 64 open at once\n");                  // (Aroma's functions can go on with it: they only pass it on)
    }
    static int told;
    if (told++ < 3 || (e < 0 && e != FS_ERROR_NOT_FOUND && told < 20)) printf("files: open %s as %s: %d, %08x\n", path, mode, (int)e, k < 64 ? (unsigned)ours[k] : 0);
    give(a);
    return e;
}
FSError __real_FSACloseFile(FSAClientHandle c, FSAFileHandle f);
FSError __wrap_FSACloseFile(FSAClientHandle c, FSAFileHandle f) {
    if (!is_ours(f)) return __real_FSACloseFile(c, f);
    Ask *a = take();
    OSLockMutex(&table);
    for (int k = 0; k < 64; k++) if (ours[k] == f) ours[k] = 0;
    OSUnlockMutex(&table);
    REQUEST(a)->closeFile.handle = f;
    FSError e = ask_for(a, c, FSA_COMMAND_CLOSE_FILE);
    give(a);
    return e;
}
FSError __real_FSASetPosFile(FSAClientHandle c, FSAFileHandle f, uint32_t pos);
FSError __wrap_FSASetPosFile(FSAClientHandle c, FSAFileHandle f, uint32_t pos) {
    if (!is_ours(f)) return __real_FSASetPosFile(c, f, pos);
    Ask *a = take();
    REQUEST(a)->setPosFile.handle = f; REQUEST(a)->setPosFile.pos = pos;
    FSError e = ask_for(a, c, FSA_COMMAND_SET_POS_FILE);
    give(a);
    return e;
}
FSError __real_FSAGetStatFile(FSAClientHandle c, FSAFileHandle f, FSAStat *stat);
FSError __wrap_FSAGetStatFile(FSAClientHandle c, FSAFileHandle f, FSAStat *stat) {
    if (!is_ours(f)) return __real_FSAGetStatFile(c, f, stat);
    Ask *a = take();
    REQUEST(a)->statFile.handle = f;
    FSError e = ask_for(a, c, FSA_COMMAND_STAT_FILE);
    if (e >= 0) memcpy(stat, &RESPONSE(a)->statFile.stat, sizeof *stat);
    give(a);
    return e;
}
FSError __real_FSAFlushFile(FSAClientHandle c, FSAFileHandle f);
FSError __wrap_FSAFlushFile(FSAClientHandle c, FSAFileHandle f) {
    if (!is_ours(f)) return __real_FSAFlushFile(c, f);
    Ask *a = take();
    REQUEST(a)->flushFile.handle = f;
    FSError e = ask_for(a, c, FSA_COMMAND_FLUSH_FILE);
    give(a);
    return e;
}
FSError __real_FSAWriteFile(FSAClientHandle c, void *from, uint32_t size, uint32_t n, FSAFileHandle f, uint32_t flags);
FSError __wrap_FSAWriteFile(FSAClientHandle c, void *from, uint32_t size, uint32_t n, FSAFileHandle f, uint32_t flags) {
    if (!is_ours(f)) return __real_FSAWriteFile(c, from, size, n, f, flags);
    Ask *a = take();
    FSError e = move(a, c, FSA_COMMAND_WRITE_FILE, from, size, n, f, flags);
    give(a);
    return e;
}
// The rest: what is asked about a path, and folders
static bool on_card(const char *path) { return own_files && !strncmp(path, ON_CARD, sizeof ON_CARD - 1) && strlen(path) <= FS_MAX_PATH; }
static volatile FSADirectoryHandle our_dirs[16];
static bool is_our_dir(FSADirectoryHandle d) {
    if (own_files && d) for (int k = 0; k < 16; k++) if (our_dirs[k] == d) return true;
    return false;
}
FSError __real_FSAGetStat(FSAClientHandle c, const char *path, FSAStat *stat);
FSError __wrap_FSAGetStat(FSAClientHandle c, const char *path, FSAStat *stat) {
    if (!on_card(path)) return __real_FSAGetStat(c, path, stat);
    Ask *a = take();
    strcpy(REQUEST(a)->getInfoByQuery.path, path);
    REQUEST(a)->getInfoByQuery.type = FSA_QUERY_INFO_STAT;
    FSError e = ask_for(a, c, FSA_COMMAND_GET_INFO_BY_QUERY);
    if (e >= 0) memcpy(stat, &RESPONSE(a)->statFile.stat, sizeof *stat);        // (it begins at the same place)
    give(a);
    return e;
}
FSError __real_FSAMakeDir(FSAClientHandle c, const char *path, FSMode mode);
FSError __wrap_FSAMakeDir(FSAClientHandle c, const char *path, FSMode mode) {
    if (!on_card(path)) return __real_FSAMakeDir(c, path, mode);
    Ask *a = take();
    strcpy(REQUEST(a)->makeDir.path, path);
    REQUEST(a)->makeDir.permission = mode;
    FSError e = ask_for(a, c, FSA_COMMAND_MAKE_DIR);
    give(a);
    return e;
}
FSError __real_FSARemove(FSAClientHandle c, const char *path);
FSError __wrap_FSARemove(FSAClientHandle c, const char *path) {
    if (!on_card(path)) return __real_FSARemove(c, path);
    Ask *a = take();
    strcpy(REQUEST(a)->remove.path, path);
    FSError e = ask_for(a, c, FSA_COMMAND_REMOVE);
    give(a);
    return e;
}
FSError __real_FSARename(FSAClientHandle c, const char *from, const char *to);
FSError __wrap_FSARename(FSAClientHandle c, const char *from, const char *to) {
    if (!on_card(from) || !on_card(to)) return __real_FSARename(c, from, to);
    Ask *a = take();
    strcpy(REQUEST(a)->rename.oldPath, from);
    strcpy(REQUEST(a)->rename.newPath, to);
    FSError e = ask_for(a, c, FSA_COMMAND_RENAME);
    give(a);
    return e;
}
FSError __real_FSAChangeMode(FSAClientHandle c, const char *path, FSMode mode);
FSError __wrap_FSAChangeMode(FSAClientHandle c, const char *path, FSMode mode) {
    if (!on_card(path)) return __real_FSAChangeMode(c, path, mode);
    Ask *a = take();
    strcpy(REQUEST(a)->changeMode.path, path);
    REQUEST(a)->changeMode.mode1 = mode;
    REQUEST(a)->changeMode.mode2 = 0x666;                        // (which of its bits count: as the console's own function does it)
    FSError e = ask_for(a, c, FSA_COMMAND_CHANGE_MODE);
    give(a);
    return e;
}
FSError __real_FSATruncateFile(FSAClientHandle c, FSAFileHandle f);
FSError __wrap_FSATruncateFile(FSAClientHandle c, FSAFileHandle f) {
    if (!is_ours(f)) return __real_FSATruncateFile(c, f);
    Ask *a = take();
    REQUEST(a)->truncateFile.handle = f;
    FSError e = ask_for(a, c, FSA_COMMAND_TRUNCATE_FILE);
    give(a);
    return e;
}
FSError __real_FSAOpenDir(FSAClientHandle c, const char *path, FSADirectoryHandle *d);
FSError __wrap_FSAOpenDir(FSAClientHandle c, const char *path, FSADirectoryHandle *d) {
    if (!on_card(path)) return __real_FSAOpenDir(c, path, d);
    Ask *a = take();
    strcpy(REQUEST(a)->openDir.path, path);
    FSError e = ask_for(a, c, FSA_COMMAND_OPEN_DIR);
    if (e >= 0) {
        *d = RESPONSE(a)->openDir.handle;
        int k = 0;
        OSLockMutex(&table);
        while (k < 16 && our_dirs[k]) k++;
        if (k < 16) our_dirs[k] = *d;
        OSUnlockMutex(&table);
        if (k == 16) printf("files: more than 16 folders open at once\n");
    }
    give(a);
    return e;
}
FSError __real_FSAReadDir(FSAClientHandle c, FSADirectoryHandle d, FSADirectoryEntry *entry);
FSError __wrap_FSAReadDir(FSAClientHandle c, FSADirectoryHandle d, FSADirectoryEntry *entry) {
    if (!is_our_dir(d)) return __real_FSAReadDir(c, d, entry);
    Ask *a = take();
    REQUEST(a)->readDir.handle = d;
    FSError e = ask_for(a, c, FSA_COMMAND_READ_DIR);
    if (e >= 0) memcpy(entry, &RESPONSE(a)->readDir.entry, sizeof *entry);
    give(a);
    return e;
}
FSError __real_FSARewindDir(FSAClientHandle c, FSADirectoryHandle d);
FSError __wrap_FSARewindDir(FSAClientHandle c, FSADirectoryHandle d) {
    if (!is_our_dir(d)) return __real_FSARewindDir(c, d);
    Ask *a = take();
    REQUEST(a)->rewindDir.handle = d;
    FSError e = ask_for(a, c, FSA_COMMAND_REWIND_DIR);
    give(a);
    return e;
}
FSError __real_FSACloseDir(FSAClientHandle c, FSADirectoryHandle d);
FSError __wrap_FSACloseDir(FSAClientHandle c, FSADirectoryHandle d) {
    if (!is_our_dir(d)) return __real_FSACloseDir(c, d);
    Ask *a = take();
    OSLockMutex(&table);
    for (int k = 0; k < 16; k++) if (our_dirs[k] == d) our_dirs[k] = 0;
    OSUnlockMutex(&table);
    REQUEST(a)->closeDir.handle = d;
    FSError e = ask_for(a, c, FSA_COMMAND_CLOSE_DIR);
    give(a);
    return e;
}
static int read_for_all(int argc, void *argv) {
    (void)argc; (void)argv;
    for (;;) {
        OSWaitEvent(&asked);
        got_to(2);
        job.e = is_ours(job.f) ? move(&read_ask, job.c, FSA_COMMAND_READ_FILE, piece, 1, job.n, job.f, job.flags) : __real_FSAReadFile(job.c, piece, 1, job.n, job.f, job.flags);
        got_to(3);
        OSSignalEvent(&answered);
        got_to(4);
    }
    return 0;
}
// ZLAU_TEST_CARD=KiB a millisecond: a card as slow as the console's, in Cemu (16 is about right), and half a millisecond more for every piece
static int card_speed(void) {
    static int speed = -1;
    if (speed < 0) speed = getenv("ZLAU_TEST_CARD") ? atoi(getenv("ZLAU_TEST_CARD")) : 0;
    static int from = -1;                                        // ZLAU_TEST_CARD_FROM: only from this picture on
    if (from < 0) from = getenv("ZLAU_TEST_CARD_FROM") ? atoi(getenv("ZLAU_TEST_CARD_FROM")) : 0;
    return (int)nvn_frame_count() >= from ? speed : 0;
}
static FSError through(FSAClientHandle c, uint8_t *to, uint32_t size, uint32_t n, FSAFileHandle f, uint32_t flags) {
    uint32_t all = size * n, have = 0;
    FSError e = FS_ERROR_OK;
    while (have < all) {
        uint32_t want = all - have < PIECE ? all - have : PIECE, got = 0;
        OSLockMutex(&turn);                                      // (for each piece: a short read needn't wait for a long one)
        job.c = c; job.n = want; job.f = f; job.flags = flags;
        far.n = want;
        got_to(1);
        OSSignalEvent(&asked);
        OSWaitEvent(&answered);
        e = job.e;
        if ((int32_t)e > 0) { got = (uint32_t)e; memcpy(to + have, piece, got); }
        if (card_speed() > 0) OSSleepTicks(OSMicrosecondsToTicks(500 + got / 1024 * 1000 / (uint32_t)card_speed()));
        OSUnlockMutex(&turn);
        have += got;
        if (got < want) break;                                   // the end of the file, or an error
    }
    return have || (int32_t)e >= 0 ? (FSError)(have / (size ? size : 1)) : e;
}
// Is the console's function changed by a program that runs beside us? (Its first instruction is then a jump.)
static void whose(const char *name, const void *f) {
    const uint32_t *w = f;
    printf("whose: %s at %08x: %08x %08x %08x %08x\n", name, (unsigned)(uintptr_t)f, (unsigned)w[0], (unsigned)w[1], (unsigned)w[2], (unsigned)w[3]);
}
// As early as can be, so that also the log goes past Aroma
bool files_start(void) {
    OSInitMutex(&table);
    OSInitSemaphore(&free_slots, 8);
    own_files = !getenv("ZLAU_OWN_FILES") || atoi(getenv("ZLAU_OWN_FILES"));
    return own_files;
}
// ZLAU_TEST_FILES=1: every one of these steps once, in a folder of its own
#define T "fs:/vol/external01/zlau/test_files"
static void files_test(void) {
    struct stat st;
    char b[16] = "";
    int bad = 0, step = 0, fd;
#define OK(x) do { step++; if (!(x)) { bad++; printf("files: test %d WRONG: %s (errno %d)\n", step, #x, errno); } } while (0)
    unlink(T "/one"); unlink(T "/two"); rmdir(T);
    OK(stat(T, &st) != 0);
    OK(mkdir(T, 0777) == 0);
    OK(stat(T, &st) == 0 && S_ISDIR(st.st_mode));
    OK((fd = open(T "/one", O_CREAT | O_TRUNC | O_RDWR, 0666)) >= 0);
    OK(write(fd, "0123456789", 10) == 10);
    OK(ftruncate(fd, 4) == 0);
    OK(fsync(fd) == 0 && close(fd) == 0);
    OK(stat(T "/one", &st) == 0 && st.st_size == 4);
    OK(chmod(T "/one", 0644) == 0);
    OK(rename(T "/one", T "/two") == 0);
    OK(stat(T "/one", &st) != 0 && stat(T "/two", &st) == 0);
    OK((fd = open(T "/two", O_RDONLY)) >= 0 && read(fd, b, 10) == 4 && !memcmp(b, "0123", 4) && close(fd) == 0);
    DIR *d;
    OK((d = opendir(T)) != NULL);
    for (int twice = 0; d && twice < 2; twice++) {
        int found = 0;
        for (struct dirent *e; (e = readdir(d));) found += !strcmp(e->d_name, "two") ? 1 : strcmp(e->d_name, ".") && strcmp(e->d_name, "..") ? 100 : 0;
        OK(found == 1);
        rewinddir(d);
    }
    OK(d && closedir(d) == 0);
    OK(unlink(T "/two") == 0);
    OK(rmdir(T) == 0);
    OK(stat(T, &st) != 0);
    printf("files: %d steps tried, %d wrong%s\n", step, bad, own_files ? "" : " (through Aroma)");
}
void reads_start(void) {
    if (getenv("ZLAU_TEST_FILES")) files_test();
    if (getenv("ZLAU_PEEK") && atoi(getenv("ZLAU_PEEK")) == 2) {
        whose("FSAReadFile", (const void *)__real_FSAReadFile); whose("FSAOpenFileEx", (const void *)FSAOpenFileEx);
        whose("FSACloseFile", (const void *)FSACloseFile); whose("FSASetPosFile", (const void *)FSASetPosFile); whose("FSAWriteFile", (const void *)FSAWriteFile);
        whose("FSAGetStatFile", (const void *)FSAGetStatFile); whose("IOS_Ioctlv", (const void *)IOS_Ioctlv); whose("IOS_Ioctl", (const void *)IOS_Ioctl);
    }
    const char *how = getenv("ZLAU_READS");
    if (how && !strcmp(how, "direct")) { printf("reads: directly\n"); return; }
    int core = how && *how >= '0' && *how <= '2' ? *how - '0' : 2;
    static OSThread t;
    static uint8_t stack[16384] __attribute__((aligned(16)));
    OSInitMutex(&turn);
    OSInitEvent(&asked, FALSE, OS_EVENT_MODE_AUTO);
    OSInitEvent(&answered, FALSE, OS_EVENT_MODE_AUTO);
    if (!OSCreateThread(&t, read_for_all, 0, NULL, stack + sizeof stack, sizeof stack, 6, (OSThreadAttributes)(1 << core))) return;
    OSSetThreadName(&t, "files");
    OSResumeThread(&t);
    one_reader = true;
    printf("reads: by one thread on core %d, %d KiB at a time%s\n", core, PIECE >> 10, own_files ? "; files on the card past Aroma" : "");
}
FSError __wrap_FSAReadFile(FSAClientHandle c, void *to, uint32_t size, uint32_t n, FSAFileHandle f, uint32_t flags) {
    uint32_t core = OSGetCoreId();
    volatile Read *r = &reads[core][os_add(&count[core], 1) & 7];
    r->t = OSGetCurrentThread(); r->to = to; r->size = size * n; r->file = (uint32_t)f; r->took = ~0u; r->began = OSGetTick();
    FSError e = one_reader ? through(c, to, size, n, f, flags) : __real_FSAReadFile(c, to, size, n, f, flags);
    r->result = (int32_t)e; r->took = OSGetTick() - r->began;
    return e;
}
void reads_say(void (*say)(const char *format, ...)) {
    uint32_t now = OSGetTick();
    if (own_files) for (int k = 0; k < 32; k++) if (small_steps[k].n) say("files: step %x: %u times, at most %u us\n", k, (unsigned)small_steps[k].n, (unsigned)small_steps[k].most);
    if (own_files) say("files: at most %u us for a free slot\n", (unsigned)small_steps[0].wait);
    if (one_reader) say("the reader: step %u of 4 with %u bytes; asked %u us ago, running %u, answered %u, told %u\n", (unsigned)far.step, (unsigned)far.n, (unsigned)OSTicksToMicroseconds(now - far.at[1]),
                        (unsigned)OSTicksToMicroseconds(now - far.at[2]), (unsigned)OSTicksToMicroseconds(now - far.at[3]), (unsigned)OSTicksToMicroseconds(now - far.at[4]));
    for (int core = 0; core < 3; core++) {
        uint32_t n = count[core];
        say("reads on core %d: %u\n", core, (unsigned)n);
        for (uint32_t k = n < 8 ? 0 : n - 8; k != n; k++) {
            const volatile Read *r = &reads[core][k & 7];
            say("  %s: %u bytes to %08x, file %08x, began %u ms ago, ", os_host_name((const OSThread *)r->t), (unsigned)r->size, (unsigned)r->to, (unsigned)r->file, (unsigned)OSTicksToMilliseconds(now - r->began));
            if (r->took == ~0u) say("NOT BACK\n"); else say("%u us, gave %d\n", (unsigned)OSTicksToMicroseconds(r->took), (int)r->result);
        }
    }
}

// ZLAU_TEST_READS=core,bytes,pause in us,file: over and over, from other places in the file, and to other places in a cache line every second time.
// Every round through the file has to give the same numbers.
static int core_, bytes_, pause_;
static char file_[200];
static int reader(int argc, void *argv) {
    (void)argc; (void)argv;
    uint8_t *m = memalign(64, (size_t)bytes_ + 128);
    int fd = open(file_, O_RDONLY);
    long end = fd >= 0 ? lseek(fd, 0, SEEK_END) / bytes_ : 0;
    printf("reads: core %d, %d bytes, %ld pieces of %s\n", core_, bytes_, end, file_);
    if (!m || end < 1) { printf("reads: can't\n"); return 0; }
    if (end > 256) end = 256;
    static uint32_t sum[256];
    uint32_t wrong = 0;
    for (uint32_t n = 0;; n++) {
        long k = (long)(n * 37u % (uint32_t)end);
        uint8_t *to = m + (n & 1 ? 20 : 0);
        if (lseek(fd, k * bytes_, SEEK_SET) < 0 || read(fd, to, (size_t)bytes_) != bytes_) wrong++;
        uint32_t s = 1;
        for (int i = 0; i + 4 <= bytes_; i += 4) s = s * 31 + *(uint32_t *)(to + i);
        if (!sum[k]) sum[k] = s; else if (sum[k] != s) wrong++;
        if (n % 200 == 0) { printf("reads: %u done, %u wrong\n", (unsigned)n, (unsigned)wrong); if (own_files) printf("files: longest since the last time: position %u us, read %u, write %u, flush %u, open %u, close %u; for a slot %u\n", (unsigned)small_steps[0x12].most, (unsigned)small_steps[0xF].most, (unsigned)small_steps[0x10].most, (unsigned)small_steps[0x17].most, (unsigned)small_steps[0xE].most, (unsigned)small_steps[0x15].most, (unsigned)small_steps[0].wait); for (int k = 0; k < 32; k++) small_steps[k].most = small_steps[k].wait = 0; }
        if (pause_) OSSleepTicks((OSTime)OSMicrosecondsToTicks(pause_));
    }
}
void reads_test(void) {
    const char *s = getenv("ZLAU_TEST_READS");
    static OSThread t;
    static uint8_t stack[16384] __attribute__((aligned(16)));
    if (!s || sscanf(s, "%d,%d,%d,%199s", &core_, &bytes_, &pause_, file_) != 4 || core_ < 0 || core_ > 2 || bytes_ < 64) return;
    OSCreateThread(&t, reader, 0, NULL, stack + sizeof stack, sizeof stack, 10, (OSThreadAttributes)(1 << core_));    // (10: as the game's thread that reads)
    OSSetThreadName(&t, "reader");
    OSResumeThread(&t);
}

// ZLAU_TEST_SHARED=seconds,file: in place of the game, core 0 reads 866688 bytes to the same place over and over while the others go through that memory.
// 1: by the one thread; 2: directly, the others read somewhere else; 3: directly, the others read there; 4: directly, one of them also writes there.
static uint8_t *shared, *elsewhere;
static volatile int part;
static volatile uint32_t rounds, bad, passes[3];
enum { SHARED = 866688 };
static int beside(int argc, void *argv) {
    (void)argc;
    int core = (int)(intptr_t)argv;
    for (;; passes[core]++) {
        volatile uint32_t *p = (volatile uint32_t *)(part >= 3 ? shared : elsewhere);
        uint32_t s = 0;
        for (uint32_t i = 0; i < SHARED / 4; i += 8) { s += p[i]; if (part == 4 && core == 1 && !(i & 1023)) p[i + 1] = s; }
        if (!(passes[core] & 15)) OSSleepTicks(OSMicrosecondsToTicks(200));
    }
    return 0;
}
static int again(int argc, void *argv) {
    (void)argc; (void)argv;
    int fd = open(file_, O_RDONLY);
    for (;; rounds++) if (fd < 0 || lseek(fd, 0, SEEK_SET) < 0 || read(fd, shared, SHARED) != SHARED) { bad++; OSSleepTicks(OSMillisecondsToTicks(10)); }
    return 0;
}
static int tell(int argc, void *argv) {
    (void)argc;
    int seconds = (int)(intptr_t)argv;
    for (part = 1; part <= 4; part++) {
        one_reader = part == 1;
        for (int t = 1; t <= seconds; t++) {
            OSSleepTicks(OSSecondsToTicks(1));
            printf("shared: part %d, %d s: %u reads, %u bad, the others %u and %u times through\n", part, t, (unsigned)rounds, (unsigned)bad, (unsigned)passes[1], (unsigned)passes[2]);
        }
    }
    printf("shared: all done, nothing froze\n");
    wiiu_ended(0);
    return 0;
}
static void on_core(OSThreadEntryPointFn f, int arg, int prio, int core) {
    OSThread *t = memalign(16, sizeof *t);
    uint8_t *stack = memalign(16, 16384);
    if (!t || !stack || !OSCreateThread(t, f, 0, (char *)(intptr_t)arg, stack + 16384, 16384, prio, (OSThreadAttributes)(1 << core))) return;
    OSSetThreadName(t, "shared");
    OSResumeThread(t);
}
bool shared_test(void) {
    int seconds = 0;
    if (!getenv("ZLAU_TEST_SHARED") || sscanf(getenv("ZLAU_TEST_SHARED"), "%d,%199s", &seconds, file_) != 2) return false;
    shared = memalign(0x10000, SHARED + 0x10000); elsewhere = memalign(0x10000, SHARED + 0x10000);
    if (!shared || !elsewhere) return false;
    part = 1;
    on_core((OSThreadEntryPointFn)beside, 1, 20, 1); on_core((OSThreadEntryPointFn)beside, 2, 20, 2);
    on_core((OSThreadEntryPointFn)again, 0, 10, 0); on_core((OSThreadEntryPointFn)tell, seconds, 5, 2);
    return true;
}

// ZLAU_TEST_CLASH=seconds,file: in place of the game, what the game does all the time and the tests before did not do together: one core pushes memory out of its
// cache while the others hand things to each other. The cores change places in every part. 1: counting apart; 2: all counting in the same place;
// 3: also our own copying; 4: also files read on the core that flushes.
static uint32_t shared_count[8] __attribute__((aligned(32))), own_count[3][8] __attribute__((aligned(32)));
static volatile uint32_t turns[3], expected[3];
// The same instructions as the game's own steps between cores (cpu_atomics.c)
static inline void our_add(volatile uint32_t *p) {
    uint32_t v;
    __asm__ volatile("lwsync\n1: lwarx %0, 0, %1\n addi %0, %0, 1\n dcbst 0, %1\n stwcx. %0, 0, %1\n bne- 1b\n isync" : "=&b"(v) : "r"(p) : "cc", "memory");
}
static int clash(int argc, void *argv) {
    (void)argc;
    int core = (int)(intptr_t)argv, fd = open(file_, O_RDONLY);
    uint8_t *mine = memalign(64, 256 << 10), *other = memalign(64, 256 << 10);
    if (!mine || !other) return 0;
    for (;; turns[core]++) {
        int p = part;
        if (core == (p - 1) % 3) {
            for (int k = 0; k < 16; k++) { memset(mine + k * 16384, (int)turns[core], 16384); DCFlushRange(mine + k * 16384, 16384); }
            if (p == 4) { if (fd < 0 || lseek(fd, 0, SEEK_SET) < 0 || read(fd, mine, 256 << 10) != 256 << 10) bad++; }
        } else for (int k = 0; k < 2000; k++) {
            our_add(&own_count[core][0]);
            if (p >= 2) { our_add(&shared_count[0]); expected[core]++; }
        }
        if (p >= 3) copy_memory(other, mine, 256 << 10);
        if (!(turns[core] & 7)) OSSleepTicks(OSMicrosecondsToTicks(100));
    }
    return 0;
}
static int clash_tell(int argc, void *argv) {
    (void)argc;
    int seconds = (int)(intptr_t)argv;
    for (part = 1; part <= 4; part++)
        for (int t = 1; t <= seconds; t++) {
            OSSleepTicks(OSSecondsToTicks(1));
            printf("clash: part %d, %d s: rounds %u %u %u, counted together %u of %u, %u bad\n", part, t, (unsigned)turns[0], (unsigned)turns[1], (unsigned)turns[2], (unsigned)shared_count[0], (unsigned)(expected[0] + expected[1] + expected[2]), (unsigned)bad);
        }
    printf("clash: all done, nothing froze\n");
    wiiu_ended(0);
    return 0;
}
bool clash_test(void) {
    int seconds = 0;
    if (!getenv("ZLAU_TEST_CLASH") || sscanf(getenv("ZLAU_TEST_CLASH"), "%d,%199s", &seconds, file_) != 2) return false;
    part = 1; one_reader = false;
    for (int k = 0; k < 3; k++) on_core((OSThreadEntryPointFn)clash, k, 20, k);
    on_core((OSThreadEntryPointFn)clash_tell, seconds, 5, 1);
    return true;
}

// ZLAU_TEST_SMALL=seconds,file: in place of the game, as many requests to the console's file system as it takes, 32 bytes each. A core died as it began a read
// of 44 bytes (test 129): not the size counts then, but how often. 1: core 2 alone; 2: every core; 3: every core, two threads on each; 4: as 3, some of them big.
static volatile uint32_t asks[3], longest[3], slow[3], working;
static volatile bool enough;                                     // all stop asking before the program closes
static void stop_asking(void) {
    enough = true;
    for (int k = 0; k < 100 && working; k++) OSSleepTicks(OSMillisecondsToTicks(20));
    printf("%u threads still at work\n", (unsigned)working);
}
static int small(int argc, void *argv) {
    (void)argc;
    int core = (int)(intptr_t)argv & 3, second = (int)(intptr_t)argv >> 2, fd = open(file_, O_RDONLY);
    uint8_t *m = memalign(64, 128 << 10);
    os_add(&working, 1);
    for (uint32_t n = 0; m && !enough;) {
        int p = part;
        if ((p == 1 && core != 2) || (p < 3 && second)) { OSSleepTicks(OSMillisecondsToTicks(20)); continue; }
        int size = p == 4 && !(++n & 63) ? 128 << 10 : 32;
        OSTime from = OSGetSystemTime();
        if (fd < 0 || lseek(fd, 0, SEEK_SET) < 0 || read(fd, m, (size_t)size) != size) { bad++; OSSleepTicks(OSMillisecondsToTicks(10)); }
        uint32_t took = (uint32_t)OSTicksToMicroseconds(OSGetSystemTime() - from);
        if (took > longest[core]) longest[core] = took;
        if (took > 1000000) os_add(&slow[core], 1);
        os_add(&asks[core], 1);
    }
    if (fd >= 0) close(fd);
    os_add(&working, -1);
    return 0;
}
static int small_tell(int argc, void *argv) {
    (void)argc;
    int seconds = (int)(intptr_t)argv;
    for (part = 1; part <= 4; part++)
        for (int t = 1; t <= seconds; t++) {
            OSSleepTicks(OSSecondsToTicks(1));
            printf("small: part %d, %d s: requests %u %u %u, longest %u %u %u us, over a second %u %u %u, %u bad\n", part, t, (unsigned)asks[0], (unsigned)asks[1], (unsigned)asks[2],
                   (unsigned)longest[0], (unsigned)longest[1], (unsigned)longest[2], (unsigned)slow[0], (unsigned)slow[1], (unsigned)slow[2], (unsigned)bad);
            longest[0] = longest[1] = longest[2] = 0;
        }
    printf("small: all done, nothing froze\n");
    stop_asking();
    wiiu_ended(0);
    return 0;
}
bool small_test(void) {
    int seconds = 0;
    if (!getenv("ZLAU_TEST_SMALL") || sscanf(getenv("ZLAU_TEST_SMALL"), "%d,%199s", &seconds, file_) != 2) return false;
    part = 1; one_reader = false;
    for (int k = 0; k < 6; k++) on_core((OSThreadEntryPointFn)small, k % 3 | k / 3 << 2, 20, k % 3);
    on_core((OSThreadEntryPointFn)small_tell, seconds, 5, 1);
    return true;
}

// ZLAU_TEST_STORM=seconds,file: the requests of small() on every core, and behind them less important threads that are in the middle of a step between cores
// nearly all the time, so that nearly every answer interrupts one. 1: the game's own instructions; 2: the console's own function; 3: half steps: a word is
// reserved again and again, and the other cores write there; 4: all of it, and caches being flushed.
static volatile uint32_t storm;
static void half_step(volatile uint32_t *p) {
    uint32_t v;
    __asm__ volatile("lwarx %0, 0, %1" : "=r"(v) : "r"(p) : "memory");
}
static int between(int argc, void *argv) {
    (void)argc;
    int core = (int)(intptr_t)argv;
    uint8_t *m = memalign(64, 64 << 10);
    os_add(&working, 1);
    for (uint32_t n = 0; m && !enough; n++) {
        uint32_t how = storm == 4 ? n % 3 + 1 : storm;
        for (int k = 0; k < 500; k++) {
            if (how == 1) { our_add(&shared_count[0]); expected[core]++; }
            else if (how == 2) { os_add(&shared_count[0], 1); expected[core]++; }
            else { half_step(&shared_count[1]); half_step(&shared_count[1]); shared_count[1] = (uint32_t)k; }
        }
        if (storm == 4) { memset(m, (int)n, 64 << 10); DCFlushRange(m, 64 << 10); }
        turns[core]++;
    }
    os_add(&working, -1);
    return 0;
}
static int storm_tell(int argc, void *argv) {
    (void)argc;
    int seconds = (int)(intptr_t)argv;
    for (storm = 1; storm <= 4; storm++)
        for (int t = 1; t <= seconds; t++) {
            OSSleepTicks(OSSecondsToTicks(1));
            printf("storm: part %u, %d s: requests %u %u %u, longest %u %u %u us, steps %u of %u, rounds %u %u %u, %u bad\n", (unsigned)storm, t, (unsigned)asks[0], (unsigned)asks[1], (unsigned)asks[2],
                   (unsigned)longest[0], (unsigned)longest[1], (unsigned)longest[2], (unsigned)shared_count[0], (unsigned)(expected[0] + expected[1] + expected[2]), (unsigned)turns[0], (unsigned)turns[1], (unsigned)turns[2], (unsigned)bad);
            longest[0] = longest[1] = longest[2] = 0;
        }
    printf("storm: all done, nothing froze\n");
    stop_asking();
    wiiu_ended(0);
    return 0;
}
bool storm_test(void) {
    int seconds = 0;
    if (!getenv("ZLAU_TEST_STORM") || sscanf(getenv("ZLAU_TEST_STORM"), "%d,%199s", &seconds, file_) != 2) return false;
    part = 3; storm = 1; one_reader = false;
    for (int k = 0; k < 6; k++) on_core((OSThreadEntryPointFn)small, k % 3 | k / 3 << 2, 20, k % 3);
    for (int k = 0; k < 3; k++) on_core((OSThreadEntryPointFn)between, k, 25, k);
    on_core((OSThreadEntryPointFn)storm_tell, seconds, 5, 1);
    return true;
}
