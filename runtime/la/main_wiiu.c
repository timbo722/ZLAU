// The Wii U program: loads the libraries of translated code, starts the game, writes the log.
// On the SD card, folder zlau/: game/ (exefs and romfs), textures/ (made by tools/m6/textures.py, laid over romfs), or lite/ (the same
// without pixels, for the speed test), save/, settings.txt
// (lines NAME=value, the same names as the PC build's), log.txt (written).
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "boot.h"
#include "guest_memory.h"
#include "kernel.h"
#include "main_wiiu.h"
#include "sound.h"
#include "services/saves.h"
#include "nvn/nvn.h"
#include "nvn/commands.h"
#include "interpret.h"
#include "rt_rpl.h"
#include "timing.h"
#include <coreinit/debug.h>
#include <coreinit/dynload.h>
#include <coreinit/exception.h>
#include <coreinit/context.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <stdio.h>
#include <string.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <whb/log.h>
#include <whb/log_console.h>
#include <whb/proc.h>
#include <coreinit/systeminfo.h>
#include <proc_ui/procui.h>
#include <sysapp/launch.h>

#define SD ZLAU_SD

// ---- the log: anyone's printf goes to a buffer, which the saver thread writes out
static volatile int finish, finished;
const char *volatile saver_step = "not started";
volatile uint32_t saver_beat;
OSThread saver_thread;
static char log_small[1 << 16], *log_buf = log_small;
static uint32_t log_size = sizeof log_small, log_lost;       // (a power of two)
static uint32_t log_in, log_out;
static OsMutex log_lock = OS_MUTEX_INIT;
static int log_fd = -1;
static ssize_t log_write(struct _reent *r, void *fd, const char *p, size_t n) {
    (void)r; (void)fd;
    os_lock(&log_lock);
    size_t i = 0;
    for (; i < n && log_in - log_out < log_size; i++) log_buf[log_in++ % log_size] = p[i];
    log_lost += (uint32_t)(n - i);
    os_unlock(&log_lock);
    return (ssize_t)n;
}
void log_wait(void) { for (int i = 0; i < 400 && log_in - log_out > log_size / 2; i++) OSSleepTicks(OSMillisecondsToTicks(10)); }  // for long lists
static void log_flush(void) {
    static char out[4096];
    static bool unsaved;
    for (;;) {
        uint32_t n = 0;
        os_lock(&log_lock);
        while (n < sizeof out && log_out != log_in) out[n++] = log_buf[log_out++ % log_size];
        os_unlock(&log_lock);
        if (!n) break;
        if (log_fd >= 0) { write(log_fd, out, n); unsaved = true; }
    }
    static OSTime last;                                         // without this the file stays empty if the console has to be switched off
    if (unsaved && log_fd >= 0 && (finish || !nvn_frame_count() || OSGetSystemTime() - last > (OSTime)OSSecondsToTicks(3))) {
        fsync(log_fd);
        last = OSGetSystemTime(); unsaved = false;
    }
}
uint32_t log_peek(uint32_t *from, char *to, uint32_t size) {
    uint32_t n = 0;
    if (!OSTryLockMutex(&log_lock)) return 0;                   // (never waits: whoever holds it may be what stands still)
    if (log_in - *from > log_size) *from = log_in > log_size ? log_in - log_size : 0;
    for (; n < size && *from + n != log_in; n++) to[n] = log_buf[(*from + n) % log_size];
    os_unlock(&log_lock);
    return n;
}
bool holding(void) {
    static int on = -1;
    if (on < 0) on = getenv("ZLAU_HOLD") && atoi(getenv("ZLAU_HOLD"));
    return on;
}
static struct { char name[160]; void *data; size_t size; bool saved; } held[24];
static volatile uint32_t nheld;
bool hold_file(const char *name, void *data, size_t size) {
    // What is kept here is missing for the game: 24 pictures are 63 MiB, and there are about 40 besides the game's own pictures. (Seen on a real Wii U, 30 Dec 2026:
    // the game ended because there was no memory left for a list of commands.) So the game always keeps 16 MiB.
    if (data && !os_memory_left(16u << 20)) { printf("hold: %s is left out, the game needs the memory\n", name); free(data); return false; }
    uint32_t k = data ? os_add(&nheld, 1) : ~0u;
    if (k >= sizeof held / sizeof *held) { printf("hold: no room for %s\n", name); free(data); return false; }
    snprintf(held[k].name, sizeof held[k].name, "%s", name);
    held[k].size = size;
    held[k].data = data;
    return true;
}
bool hold_write(void) {
    bool ok = true;
    for (uint32_t k = 0; k < sizeof held / sizeof *held; k++) {
        if (!held[k].data || held[k].saved) continue;
        saver_beat = (uint32_t)OSTicksToSeconds(OSGetSystemTime());
        int fd = open(held[k].name, O_CREAT | O_TRUNC | O_WRONLY, 0666);
        held[k].saved = fd >= 0 && write(fd, held[k].data, held[k].size) == (ssize_t)held[k].size;
        if (fd >= 0) close(fd);
        if (!held[k].saved) { printf("hold: %s NOT saved\n", held[k].name); ok = false; }
    }
    log_flush();
    return ok;
}
static void log_bigger(void) {                              // before the game runs: room for a whole run
    char *b = holding() ? malloc(2 << 20) : NULL;
    if (!b) return;
    log_flush();
    os_lock(&log_lock);
    for (uint32_t k = log_in > log_size ? log_in - log_size : 0; k != log_in; k++) b[k % (2 << 20)] = log_buf[k % log_size];     // (also what is on the card: log_peek)
    log_buf = b;
    log_size = 2 << 20;
    os_unlock(&log_lock);
}
static const devoptab_t log_dev = { .name = "zlaulog", .write_r = log_write };

static OsMutex atomic_locks[64];
void rt_atomic_lock(uint32_t bucket) { os_lock(&atomic_locks[bucket]); }
void rt_atomic_unlock(uint32_t bucket) { os_unlock(&atomic_locks[bucket]); }

void rt_atomic_pause(void) { OSSleepTicks(OSMicrosecondsToTicks(20)); }

static volatile int ended, ended_code;
void wiiu_ended(int code) { ended_code = code; ended = 1; }

static void settings(const char *file) {
    FILE *f = fopen(file, "r");
    char line[512];
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *v = strchr(line, '=');
        if (!v || line[0] == '#') continue;
        *v++ = 0;
        setenv(line, v, 1);
    }
    if (f) fclose(f);
    setenv("LAA_SAVE_DIR", SD "/save", 0);
    setenv("LAA_FONT_DIR", SD "/fonts", 0);              // the player's own copy of the console's fonts, if there is one
    setenv("LAA_RES_DIR", "fs:/vol/content", 0);        // the free ones that come with it
    setenv("LAA_HOST_FONT", "fs:/vol/content/font/DejaVuSans.ttf", 0);
    setenv("LAA_HANDHELD", "1", 0);
}

extern uint32_t g_simd_arena_size;
extern void (*g_simd_oob_log)(uint32_t kind, uint32_t ea, uint64_t pc, uint64_t lr);
static void *library(const char *name, const char *function) {
    OSDynLoad_Module m = NULL;
    void *f = NULL;
    int r = OSDynLoad_Acquire(name, &m);
    if (r == 0) r = OSDynLoad_FindExport(m, OS_DYNLOAD_EXPORT_FUNC, function, &f);
    if (r != 0 || !f) { fprintf(stderr, "libraries: %s: error %#x\n", name, (unsigned)r); return NULL; }
    return f;
}
static void oob(uint32_t kind, uint32_t ea, uint64_t pc, uint64_t lr) { g_simd_oob_log(kind, ea, pc, lr); }
#ifdef ZLAU_ONE_PROGRAM                                          // M5: only the code the test needs, all in this program
const GameLibModule *mod_rtld(void), *mod_main(void), *mod_subsdk0(void), *mod_subsdk1(void), *mod_sdk(void);
static int libraries(void) {
    dispatch_register(mod_rtld()); dispatch_register(mod_main()); dispatch_register(mod_sdk());
    dispatch_register(mod_subsdk0()); dispatch_register(mod_subsdk1());
    (void)library; (void)oob;
    return 0;
}
#else
static int libraries(void) {
    static const char *const names[] = { "zlau_rtld", "zlau_main0", "zlau_main1", "zlau_main2", "zlau_main3", "zlau_subsdk0", "zlau_subsdk1", "zlau_sdk" };
    OSTime t = OSGetSystemTime();
    void (*set_hooks)(const RtHooks *) = library("zlau_rt.rpl", "zlau_rt_set_hooks");
    if (!set_hooks) return -1;
    static RtHooks h = { rt_dispatch_miss, rt_svc, rt_udf, rt_brk, rt_ticks, rt_hook, rt_setjmp_slot, rt_setjmp_save,
                         rt_atomic_lock, rt_atomic_unlock, oob, 0 };
    h.arena_size = gmem_real_end - (uint32_t)GUEST_LO;
    set_hooks(&h);
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        char file[32];
        snprintf(file, sizeof file, "%s.rpl", names[i]);
        const GameLibModule *(*get)(void) = library(file, "zlau_rpl_get_module");
        if (!get) return -1;
        const GameLibModule *m = get();
        dispatch_register(m);
        printf("libraries: %s, %u functions, first at %p\n", names[i], (unsigned)m->fn_count, (void *)m->fn_ptrs[0]);
        log_flush();
    }
    printf("libraries: %u ms\n", (unsigned)OSTicksToMilliseconds(OSGetSystemTime() - t));
    return 0;
}
#endif

static void *run(void *arg) {
    (void)arg;
    static char over[64];                                       // ZLAU_OVER=folder: laid over the game's files. Nothing after the =: nothing
    struct stat st;
    snprintf(over, sizeof over, SD "/%s", getenv("ZLAU_OVER") ? getenv("ZLAU_OVER") : getenv("ZLAU_DRAW") && atoi(getenv("ZLAU_DRAW")) ? "stubs" : "lite");
    bool found = over[sizeof SD] && stat(over, &st) == 0;
    if (!found) fprintf(stderr, "romfs: nothing laid over it (%s)\n", over);
    if (gmem_reserve() != 0) { wiiu_ended(1); return NULL; }
    memory_check();
    if (libraries() != 0) { wiiu_ended(1); return NULL; }
    extern void gpu_begin(void);
    if (getenv("ZLAU_DRAW") && atoi(getenv("ZLAU_DRAW"))) gpu_begin();       // (after the game got its memory)
    if (getenv("ZLAU_TEST_SLOW")) OSSleepTicks(OSSecondsToTicks((OSTime)atoi(getenv("ZLAU_TEST_SLOW"))));      // as if the SD card took that long: Cemu loads much faster than the console
    if (boot(SD "/game/exefs", SD "/game/romfs", found ? over : NULL) != 0) wiiu_ended(1);
    return NULL;
}

// ---- the speed test (M5): which area is next, what the TV shows, the results
static const char *const areas[] = { "village", "overworld", "dungeon", "house" };
static int next_test(char *name, size_t size) {                 // one area per start, in turns. next.txt: how many were started
    int n = 0;
    FILE *f = fopen(SD "/next.txt", "r");
    if (f) { if (fscanf(f, "%d", &n) != 1) n = 0; fclose(f); }
    snprintf(name, size, "%s", getenv("ZLAU_AREA") ? getenv("ZLAU_AREA") : areas[(unsigned)n % 4]);
    const char *list = getenv("ZLAU_AREAS");                    // or these, in turns: name,name,...
    if (list && *list) {
        unsigned many = 1, k;
        for (const char *c = list; *c; c++) many += *c == ',';
        for (k = (unsigned)n % many; k; k--) list = strchr(list, ',') + 1;
        snprintf(name, size, "%.*s", (int)strcspn(list, ","), list);
    }
    if ((f = fopen(SD "/next.txt", "w"))) { fprintf(f, "%d\n", n + 1); fclose(f); }
    mkdir(SD "/results", 0777);
    return n + 1;
}
// Our text only while the screen is ours. With drawing it never is: this text and the game's picture each want the graphics chip for themselves. Text on
// a screen nobody had set up, and handing the screen from one to the other, both left the console without a picture (26 December).
static bool screen_is_ours;
bool screen_ours(void) { return screen_is_ours; }
static void screen_start(int number, const char *name) {
    if (getenv("ZLAU_DRAW") && atoi(getenv("ZLAU_DRAW"))) return;           // (nvn/gpu_wiiu.c shows a bar)
    WHBLogConsoleInit();
    WHBLogConsoleSetColor(0x20304000);
    screen_is_ours = true;
    WHBLogPrintf("ZLAU speed test %d (%d of 4): %s", number, (number - 1) % 4 + 1, name);
    WHBLogPrint("There is no game picture or sound. Leave it running, it ends by itself.");
    WHBLogConsoleDraw();
}
static void screen_end(int code, int number, const char *name, bool saved) {
    if (getenv("ZLAU_DRAW") && atoi(getenv("ZLAU_DRAW"))) return;
    char text[128];
    timing_summary(text, sizeof text);
    WHBLogPrint("");
    if (text[0]) { WHBLogPrintf("%s:", name); WHBLogPrint(text); }
    if (!saved) WHBLogPrintf("The SD card doesn't answer (%s). Please take a photo of this.", saver_step);
    else WHBLogPrint(code ? "It stopped early. Its log is saved, that helps too." : "Finished. The results are saved on the SD card.");
    WHBLogPrint((number - 1) % 4 < 3 ? "Press HOME, close it, and start it again for the next area." : "That was the last area. Press HOME and close it.");
    WHBLogPrint("If HOME does nothing: hold the power button until it is off. Nothing is lost.");
    WHBLogConsoleDraw();
}
static bool put(const char *name, const char *end, const void *data, size_t size) {
    char file[128];
    snprintf(file, sizeof file, "%s%s", name, end);
    int fd = open(file, O_CREAT | O_TRUNC | O_WRONLY, 0666);
    bool ok = fd >= 0 && write(fd, data, size) == (ssize_t)size;
    if (fd >= 0) close(fd);
    return ok;
}
static void results(const char *name) {
    uint32_t n, m;
    const FrameTime *f = timing_get(&n);
    const uint32_t *s = samples_get(&m);
    bool ok = put(name, "_frames.bin", f, n * sizeof *f);
    log_flush();
    extern uint8_t *audio_kept(uint32_t *size);                 // services/audio.c
    uint32_t sound_size = 0;
    uint8_t *sound = audio_kept(&sound_size);
    if (sound) { ok = put(name, "_sound.wav", sound, sound_size) && ok; free(sound); }
    if (!m) printf("results: no samples\n");
    else ok = ok && put(name, "_samples.bin", s, m * 4);
    uint32_t deep;
    const uint32_t *stack = stacks_get(&deep);
    if (deep) ok = put(name, "_stacks.bin", stack, deep * 4) && ok;
    uint32_t marks;
    const ThreadNote *note = timeline_get(&marks);
    if (marks) { ok = put(name, "_threads.bin", note, marks * sizeof *note) && ok; printf("timeline: %u notes\n", (unsigned)marks); }
    unsigned from, to;                                          // ZLAU_DUMP=from,to (hex): game memory as it is at the end
    if (getenv("ZLAU_DUMP") && sscanf(getenv("ZLAU_DUMP"), "%x,%x", &from, &to) == 2) put(name, "_memory.bin", guest_mem + from, to - from);
    samples_report();
    printf("results: %u frames, %u samples%s\n", (unsigned)n, (unsigned)m / 2, ok ? "" : ", NOT saved");
    log_flush();
    char *text = malloc(1 << 20);                               // a copy of the log next to them
    if (log_fd >= 0) close(log_fd);                             // (the console doesn't open a file twice)
    int fd = open(SD "/log.txt", O_RDONLY);
    ssize_t k = fd >= 0 && text ? read(fd, text, 1 << 20) : 0;
    if (fd >= 0) close(fd);
    if (k > 0) put(name, "_log.txt", text, (size_t)k);
    log_fd = open(SD "/log.txt", O_WRONLY | O_APPEND);
    free(text);
}

// Everything that goes to the SD card while the game runs. Its own thread, away from the core of the game's main thread: if the
// card doesn't answer, the main program and the HOME button still do.
static char result[96];
static int saver(int argc, void *argv) {
    (void)argc; (void)argv;
    unsigned memory_at = 1200;
    while (!finish) {
        saver_beat = (uint32_t)OSTicksToSeconds(OSGetSystemTime());
        OSSleepTicks(OSMillisecondsToTicks(50));
        unsigned now = (unsigned)nvn_frame_count();
        static uint32_t first, told;                            // how long loading takes, and that this thread still runs
        if (!first) first = saver_beat;
        if (!now && saver_beat - first >= told + 5) { told = saver_beat - first; printf("loading: %u s\n", (unsigned)told); }
        if (now >= memory_at) { os_memory(); memory_at += 900; }
        if (!timing_on()) watch_tell_crashes();
        // From the timed frames on nothing of ours is written until the game has stopped: twice a run froze at such a write.
        if (timing_on() && now >= 2095 && !nvn_drawing) { saver_step = "resting"; continue; }
        if (holding() && now) { saver_step = "resting"; continue; }
        saver_step = "writing the log";
        log_flush();
        saver_step = "waiting";
    }
    printf("saver: the game is over\n");
    gpu_ending();
    if (timing_on()) { saver_step = "stopping the samples"; samples_stop(); }
    printf("saver: samples stopped\n");
    saver_step = "stopping the game";
    os_stop_all();
    printf("saver: game stopped\n");
    saver_step = "finishing the safe copy of the save";
    saves_finish();
    saver_step = "writing the end of the log";
    if (getenv("ZLAU_TEST_SAVER")) for (;;) OSSleepTicks(OSSecondsToTicks(1));    // as if the card never answered
    if (log_lost) printf("log: %u letters had no room\n", (unsigned)log_lost);
    log_flush();
    printf("saver: log written\n");
    saver_step = "writing the pictures";
    hold_write();
    if (timing_on()) { saver_step = "writing the results"; results(result); }
    interpret_report();
    saver_step = "listing the threads";
    if (ended_code) kernel_dump_threads();
    os_plugins_awake();
    saver_step = "closing the log";
    log_flush();
    if (log_fd >= 0) close(log_fd);
    log_fd = -1;
    saver_step = "done";
    finished = 1;
    return 0;
}

// While the game draws, the HOME Menu can't simply open over it: it takes the screen's memory and the fast memory, and our textures and targets are in
// there. So then HOME means: stop the game, save the log, and go to the Wii U Menu.
static uint32_t home_pressed(void *arg) { (void)arg; printf("HOME was pressed\n"); wiiu_ended(0); return 0; }

static bool running(void) {                                     // (handles the HOME button)
    if (!timing_on()) return WHBProcIsRunning();
    watch_main_away(true);
    bool r = WHBProcIsRunning();
    watch_main_away(false);
    return r;
}
int main(void) {
    WHBProcInit();
    mkdir(SD, 0777);
    log_fd = open(SD "/log.txt", O_CREAT | O_TRUNC | O_WRONLY, 0666);
    devoptab_list[STD_OUT] = devoptab_list[STD_ERR] = &log_dev;
    setvbuf(stdout, NULL, _IOLBF, 1024);
    setvbuf(stderr, NULL, _IOLBF, 1024);
    for (int i = 0; i < 64; i++) os_mutex_init(&atomic_locks[i]);
    settings(SD "/settings.txt");
    char name[64] = "";
    int number = timing_on() ? next_test(name, sizeof name) : 0;
    if (number) {
        char file[128];
        snprintf(file, sizeof file, SD "/tests/%s/settings.txt", name);
        settings(file);
        const char *walk = getenv("ZLAU_WALK"), *script = getenv("LAA_INPUT_SCRIPT");       // tests: another way to go than the test's own, which begins at frame 2100
        if (walk && script) {
            char own[600];
            const char *end = strstr(script, ",2100:");
            snprintf(own, sizeof own, "%.*s,%s", end ? (int)(end - script) : (int)strlen(script), script, walk);
            setenv("LAA_INPUT_SCRIPT", own, 1);
            unsetenv("LAA_INPUT_LOOP");
            printf("walk: %s\n", own);
        }
        snprintf(file, sizeof file, SD "/tests/%s/save", name);
        setenv("LAA_SAVE_DIR", file, 1);
        snprintf(result, sizeof result, SD "/results/%02d_%s", number, name);
        setenv("ZLAU_RESULT", result, 1);
        printf("test %d: %s\n", number, name);
    }
    if (timing_on()) screen_start(number, name);
    bool draws = getenv("ZLAU_DRAW") && atoi(getenv("ZLAU_DRAW"));
    if (draws) {
        OSEnableHomeButtonMenu(FALSE);
        ProcUIRegisterCallback(PROCUI_CALLBACK_HOME_BUTTON_DENIED, home_pressed, NULL, 100);
    }
    log_bigger();
    extern bool files_start(void);                              // reads_wiiu.c
    if (files_start()) {                                        // the log was opened before the settings were known: again, the other way
        log_flush();
        os_lock(&log_lock);
        if (log_fd >= 0) close(log_fd);
        log_fd = open(SD "/log.txt", O_WRONLY | O_APPEND);
        os_unlock(&log_lock);
        printf("log: opened again, past Aroma%s\n", log_fd < 0 ? ": FAILED" : "");
    }
    watch_crashes(getenv("ZLAU_CRASH_TEST") ? atoi(getenv("ZLAU_CRASH_TEST")) : 0);
    log_flush();
    unsigned last_frame = getenv("ZLAU_FRAMES") ? (unsigned)atoi(getenv("ZLAU_FRAMES")) : 0;
    unsigned hang = getenv("ZLAU_TEST_HANG") ? (unsigned)atoi(getenv("ZLAU_TEST_HANG")) : 0;     // stop everything at this frame, to test watch_wiiu.c
    int seconds = getenv("ZLAU_SECONDS") ? atoi(getenv("ZLAU_SECONDS")) : 0;
    OSTime start = OSGetSystemTime();
    OSSetThreadPriority(OSGetCurrentThread(), 3);               // it only wakes up to write the log
    os_plugins_behind();
    if (timing_on()) { watch_start(result, last_frame); printf("watch: started\n"); }
    os_own_clock(!getenv("ZLAU_WAITS") || strcmp(getenv("ZLAU_WAITS"), "system"));
    reads_start();
    if (timing_on()) names_start();
    reads_test();
    atomics_check();
    net_start();
    static uint8_t saver_stack[128 << 10] __attribute__((aligned(16)));
    OSCreateThread(&saver_thread, saver, 0, NULL, saver_stack + sizeof saver_stack, sizeof saver_stack, 7, OS_THREAD_ATTRIB_AFFINITY_CPU2);
    OSSetThreadName(&saver_thread, "saver");
    OSResumeThread(&saver_thread);
    carry_beside();
    if (!carry_test() && !waits_test() && !shared_test() && !clash_test() && !small_test() && !storm_test()) os_thread_start(run, NULL, 256 << 10, 44, 1, "boot");
    while (running() && !ended) {
        watch_main_alive();
        OSSleepTicks(OSMillisecondsToTicks(50));
        if (seconds && OSTicksToSeconds(OSGetSystemTime() - start) >= seconds) wiiu_ended(0);
        if (last_frame && nvn_frame_count() >= last_frame) wiiu_ended(0);
        unsigned now = (unsigned)nvn_frame_count();
        if (hang && now >= hang && hang % 4 == 2) wiiu_ended(1);
        else if (hang && now >= hang) { os_stop_all(); if (hang & 1) for (;;) OSSleepTicks(OSMillisecondsToTicks(1000)); hang = 0; }
    }
    // (The saver first stops the game. Its threads stop where they hold nothing, so they can't block the saving.)
    printf("ended: code %d after %u s\n", ended_code, (unsigned)OSTicksToSeconds(OSGetSystemTime() - start));
    os_plugins_back();                                          // (the log and the pictures are fetched over the network)
    finish = 1;
    bool open_still = true;                                     // (HOME may have been used to leave: then the program must go)
    for (int k = 0; k < (holding() ? 2400 : 800) && !finished; k++) {    // 40 seconds, or 2 minutes if everything is still to be written
        watch_main_alive();
        OSSleepTicks(OSMillisecondsToTicks(50));
        if (open_still && !(open_still = running())) k = holding() ? 2300 : 700;
    }
    os_plugins_awake();                                         // (if the saver got stuck it is still paused, and Aroma waits for it when we leave)
    watch_closing();
    if (timing_on()) watch_stop();
    printf("closing: the watchers are gone\n");                // (these only reach the PC, over the network: the file is closed)
    sound_close();
    printf("closing: the sound is off, %s\n", open_still ? "still open" : "HOME");
    if (!open_still) { os_own_clock(false); WHBProcShutdown(); return 0; }
    if (draws) {
        extern bool gpu_stop(void);
        gpu_stop();
        printf("closing: the drawing is off\n");
        os_own_clock(false);
        SYSLaunchMenu();
        printf("closing: asked for the menu\n");
    }
    if (timing_on()) screen_end(ended_code, number, name, finished);
    OSSetThreadPriority(OSGetCurrentThread(), 16);
    while (WHBProcIsRunning()) OSSleepTicks(OSMillisecondsToTicks(50));     // until HOME is used to leave
    printf("closing: may leave\n");
    os_own_clock(false);
    watch_closing();
    WHBProcShutdown();
    printf("closing: end\n");
    return 0;
}
