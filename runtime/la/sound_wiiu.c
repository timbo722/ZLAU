// The speakers of the Wii U, TV and GamePad: two voices of the system's own mixer (AX) that go round in a ring of samples, one for each side.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#ifdef __WIIU__
#include "sound.h"
#include "os.h"
#include <coreinit/cache.h>
#include <coreinit/time.h>
#include <sndcore2/core.h>
#include <sndcore2/voice.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RING 9600                                       // 200 ms
#define AHEAD 1920                                      // 40 ms: how far in front of the speakers we write
static int16_t ring[2][RING] __attribute__((aligned(64)));
static AXVoice *voice[2];
static uint32_t at;                                     // where the next samples go
static bool playing, closed;
static int how = 1;                                     // ZLAU_SOUND, for tests: 0 silent, 2 the speakers go round in silence and we never touch them again, 3 we ask where they are once a second
static OsMutex using_it = OS_MUTEX_INIT;                // the mixer goes on until the very end: nothing may reach the voices once they are given back

void sound_open(void) {
    if (getenv("ZLAU_SOUND")) how = atoi(getenv("ZLAU_SOUND"));
    if (!how) return;
    AXInitParams init = { .renderer = AX_INIT_RENDERER_48KHZ, .pipeline = AX_INIT_PIPELINE_SINGLE };
    if (!AXIsInit()) AXInitWithParams(&init);
    DCFlushRange(ring, sizeof ring);
    for (int side = 0; side < 2; side++) {
        AXVoice *v = voice[side] = AXAcquireVoice(31, NULL, NULL);
        if (!v) { fprintf(stderr, "sound: no voice\n"); return; }
        AXVoiceBegin(v);
        AXSetVoiceType(v, 0);
        AXVoiceVeData full = { .volume = 0x8000 };
        AXSetVoiceVe(v, &full);
        AXVoiceDeviceMixData tv[6], pad[4];
        memset(tv, 0, sizeof tv);
        memset(pad, 0, sizeof pad);
        tv[side].bus[0].volume = pad[side].bus[0].volume = 0x8000;
        AXSetVoiceDeviceMix(v, AX_DEVICE_TYPE_TV, 0, tv);
        AXSetVoiceDeviceMix(v, AX_DEVICE_TYPE_DRC, 0, pad);
        AXSetVoiceSrcType(v, AX_VOICE_SRC_TYPE_LINEAR);
        AXSetVoiceSrcRatio(v, 48000.0f / (float)AXGetInputSamplesPerSec());
        AXVoiceOffsets o = { .dataType = AX_VOICE_FORMAT_LPCM16, .loopingEnabled = AX_VOICE_LOOP_ENABLED, .loopOffset = 0, .endOffset = RING - 1, .currentOffset = 0, .data = ring[side] };
        AXSetVoiceOffsets(v, &o);
        AXVoiceEnd(v);
    }
    at = AHEAD;
    printf("sound: open, %u samples a second\n", (unsigned)AXGetInputSamplesPerSec());
}

static void put(int side, uint32_t from, const int16_t *pcm, uint32_t n) {      // pcm NULL: silence
    while (n) {
        uint32_t m = RING - from < n ? RING - from : n;
        int16_t *to = ring[side] + from;
        if (pcm) { for (uint32_t i = 0; i < m; i++) to[i] = pcm[2 * i]; pcm += 2 * m; } else memset(to, 0, m * 2);
        DCStoreRange(to, m * 2);
        n -= m;
        from = (from + m) % RING;
    }
}

// Where the speakers are in the ring
static uint32_t speakers(void) {
    static uint32_t asked, place;
    static OSTime then;
    OSTime now = OSGetSystemTime();
    if (how == 3 && asked++ % 200) return (uint32_t)((place + (uint64_t)OSTicksToMicroseconds(now - then) * 48 / 1000) % RING);
    AXVoiceOffsets o;
    AXVoiceBegin(voice[0]);
    AXGetVoiceOffsets(voice[0], &o);
    AXVoiceEnd(voice[0]);
    then = now;
    return place = o.currentOffset % RING;
}
static int write_it(const int16_t *pcm, uint32_t n) {
    if (closed || !voice[0] || !voice[1]) return -1;
    uint32_t waiting = AHEAD;
    if (playing) {
        if (how == 2) return -1;
        uint32_t place = speakers();
        waiting = (at + RING - place) % RING;
        if (waiting > RING * 3 / 4 || waiting < n / 2) {        // the speakers have caught up with us, or nearly
            static int told;
            if (told++ < 10) printf("sound: too late, %u waiting\n", (unsigned)waiting);
            at = (place + AHEAD) % RING;
            for (int side = 0; side < 2; side++) put(side, place, NULL, AHEAD);
            waiting = AHEAD;
        } else if (waiting > RING / 2) return (int)waiting;     // far ahead: these are left out
    }
    if (how != 2) for (int side = 0; side < 2; side++) {
        put(side, at, pcm + side, n);
        put(side, (at + n) % RING, NULL, AHEAD);                // so that old samples aren't heard again if we are late
    }
    at = (at + n) % RING;
    if (!playing) {
        playing = true;
        for (int side = 0; side < 2; side++) { AXVoiceBegin(voice[side]); AXSetVoiceState(voice[side], AX_VOICE_STATE_PLAYING); AXVoiceEnd(voice[side]); }
    }
    return (int)(waiting + n);
}

int sound_write(const int16_t *pcm, uint32_t n) {
    os_lock(&using_it);
    int waiting = write_it(pcm, n);
    os_unlock(&using_it);
    return waiting;
}

void sound_close(void) {
    os_lock(&using_it);
    closed = true;
    os_unlock(&using_it);
    for (int side = 0; side < 2; side++) if (voice[side]) { AXVoiceBegin(voice[side]); AXSetVoiceState(voice[side], AX_VOICE_STATE_STOPPED); AXVoiceEnd(voice[side]); }
    playing = false;
    if (AXIsInit()) AXQuit();
}
#endif
