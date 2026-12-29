// For the search for freezes: where the console's own functions are (so that addresses in a report can be read), and ZLAU_AWAKE.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#include "main_wiiu.h"
#include <coreinit/dynload.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const core[] = { "OSWaitEvent", "OSWaitEventWithTimeout", "OSSignalEvent", "OSSleepThread", "OSWakeupThread", "OSSleepTicks", "OSSetAlarm", "OSCancelAlarm",
    "OSSetPeriodicAlarm", "OSLockMutex", "OSUnlockMutex", "OSWaitCond", "OSSignalCond", "OSFastMutex_Lock", "OSFastMutex_Unlock", "OSUninterruptibleSpinLock_Acquire",
    "OSUninterruptibleSpinLock_Release", "OSAcquireSpinLock", "OSReleaseSpinLock", "OSReceiveMessage", "OSSendMessage", "OSWaitSemaphore", "OSSignalSemaphore", "OSYieldThread",
    "OSSuspendThread", "OSResumeThread", "OSExitThread", "OSJoinThread", "OSDisableInterrupts", "OSRestoreInterrupts", "OSGetSystemTime", "IOS_Ioctlv", "IOS_IoctlvAsync", "IOS_Ioctl",
    "IOS_IoctlAsync", "FSAReadFile", "FSReadFile", "DCFlushRange", "DCStoreRange", "DCInvalidateRange", "OSBlockMove", "OSBlockSet", "memcpy", "memset", 0 };
static const char *const gx2[] = { "GX2Init", "GX2Flush", "GX2DrawDone", "GX2WaitTimeStamp", "GX2WaitForVsync", "GX2WaitForFlip", "GX2SwapScanBuffers", "GX2ClearColor", "GX2ClearBuffersEx",
    "GX2ClearDepthStencilEx", "GX2SetClearDepthStencil", "GX2ExpandDepthBuffer", "GX2Invalidate", "GX2SetContextState", "GX2DrawEx", "GX2DrawIndexedEx", "GX2DrawIndexedImmediateEx",
    "GX2SetPixelUniformBlock", "GX2SetVertexUniformBlock", "GX2SetPixelTexture", "GX2SetPixelShader", "GX2SetVertexShader", "GX2SetFetchShader", "GX2SetDepthBuffer", "GX2SetColorBuffer",
    "GX2CopySurface", "GX2SetShaderModeEx", "GX2SampleBottomGPUCycle", "GX2SampleTopGPUCycle", "GX2GetRetiredTimeStamp", "GX2CallDisplayList", "GX2SetDepthStencilControl", 0 };
static const char *const tcl[] = { "TCLSubmitToRing", "TCLSubmit", "TCLWaitTimeStamp", "TCLReadTimeStamp", "TCLTimestamp", "TCLAllocTilingAperture", "TCLSetHangWait", "TCLGetInfo", 0 };

static void library(const char *name, const char *const *f) {
    OSDynLoad_Module m = NULL;
    if (OSDynLoad_Acquire(name, &m) || !m) { printf("names: no %s\n", name); return; }
    char line[230];
    int n = 0;
    for (int k = 0; f[k]; k++) {
        void *p = NULL;
        if (OSDynLoad_FindExport(m, OS_DYNLOAD_EXPORT_FUNC, f[k], &p) || !p) continue;
        n += snprintf(line + n, sizeof line - (size_t)n, " %07x %s", (unsigned)(uintptr_t)p, f[k]);
        if (n > 170 || !f[k + 1]) { printf("names: %s:%s\n", name, line); n = 0; }
    }
    if (n) printf("names: %s:%s\n", name, line);
    OSDynLoad_Release(m);
}
// ZLAU_AWAKE=cores (1, 2 and 4 added up): on these, a thread below all others that never sleeps, so the core itself never does either.
static volatile uint32_t turns[3];
static int awake(int argc, const char **argv) {
    (void)argc;
    for (int c = (int)(intptr_t)argv;;) turns[c]++;
    return 0;
}
// All of them, once: for each line "library function" in zlau/ask_names.txt, its address into zlau/names.txt.
static void all_names(void) {
    FILE *in = fopen("fs:/vol/external01/zlau/ask_names.txt", "r"), *out = in ? fopen("fs:/vol/external01/zlau/names.txt", "w") : NULL;
    char lib[32], f[96], now[32] = "";
    OSDynLoad_Module m = NULL;
    unsigned n = 0;
    while (out && fscanf(in, "%31s %95s", lib, f) == 2) {
        if (strcmp(lib, now)) { strcpy(now, lib); m = NULL; if (OSDynLoad_Acquire(lib, &m)) m = NULL; }     // (kept: a library that goes again would take its place along)
        void *p = NULL;
        if (m && !OSDynLoad_FindExport(m, OS_DYNLOAD_EXPORT_FUNC, f, &p) && p) { fprintf(out, "%08x %s %s\n", (unsigned)(uintptr_t)p, lib, f); n++; }
    }
    if (out) printf("names: %u written\n", n);
    if (out) fclose(out);
    if (in) fclose(in);
}
void names_start(void) {
    if (getenv("ZLAU_NAMES")) all_names();
    library("coreinit.rpl", core);
    library("gx2.rpl", gx2);
    library("tcl.rpl", tcl);
    int cores = getenv("ZLAU_AWAKE") ? atoi(getenv("ZLAU_AWAKE")) : 0;
    static OSThread t[3];
    static uint8_t stack[3][4096] __attribute__((aligned(16)));
    for (int c = 0; c < 3; c++) if (cores >> c & 1) {
        OSCreateThread(&t[c], (OSThreadEntryPointFn)awake, 0, (char *)(intptr_t)c, stack[c] + sizeof stack[c], sizeof stack[c], 31, (OSThreadAttributes)(1 << c));
        OSSetThreadName(&t[c], "awake");
        OSResumeThread(&t[c]);
        printf("awake: core %d never rests\n", c);
    }
}
