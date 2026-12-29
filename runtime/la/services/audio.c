/*
 * audio.c - "audren:u", which mixes the game's sounds, and the IAudioDevice it hands out; "audout:u",
 * plain output of finished sound (used for the sound of movies).
 *
 * Some words: a voice plays one sound. A sample is one number of a sound; there are 48,000 a second for each speaker.
 * A buffer is a piece of memory with samples. A mix is several voices added together. Pitch is how fast, so how high,
 * a voice plays. A sink is where the finished sound goes. ADPCM is the Switch's way to pack 14 samples into 8 bytes, PCM isn't packed.
 *
 * Every 5 ms (an audio frame: 240 samples) the game's audio thread waits for a
 * signal from here, then sends RequestUpdate: the state of all its voices, memory
 * pools, effects, mixes and sinks. The reply reports each one's status, in this order:
 *
 *   header (0x40)  version, size of each part below, total size
 *   memory pools   0x10 each: state (RequestAttach -> Attached, RequestDetach -> Detached)
 *   voices         0x10 each: samples played, wave buffers played
 *   effects        0x10 each (0x90 from REV9): enabled / disabled
 *   sinks          0x20 each
 *   performance    0x10
 *   error info     0xB0: 10 error slots and a count
 *   renderer info  0x10 (REV5+): frames rendered
 *
 * Between updates one frame is mixed every 5 ms, as on the Switch but without effects
 * and splitters (this game doesn't need them):
 *   voices     their wave buffers (blocks of samples the game queues, 4 slots per voice:
 *              ADPCM, 16-bit or float) unpacked and played at their speed x pitch, times
 *              the voice's volume, added to its mix's buffers by its channel resources' volumes
 *   sub-mixes  added to their destination mix: volume x a table of how much goes from which buffer to which
 *   final mix  (mix 0) x its volume -> the device sink, which picks 2 of its buffers for the
 *              speakers (or makes 2 of 6)
 * Each voice reports the samples and buffers played; games use this as a clock too (the movie
 * player shows the frame matching its soundtrack). Audio outs (audout:u) are added on top, and
 * the result goes to sound.h (ZLAU_AUDIO_WAV=file.wav: also saved).
 * Commands from switchbrew.org/wiki/Audio_services.
 *
 * From ZLAA (Copyright (c) 2026 timbo722, MIT: see licenses/ZLAA-LICENSE).
 * Changed for ZLAU: byte order, os.h, sound.h; samples are worked out many at a time, not one by one.
 */
#include "services.h"
#include "kernel.h"
#include "../sound.h"
#include "../heard.h"
#include "../nvn/nvn.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline float le_float(const uint8_t *p) { uint32_t w = le_ld32(p); float v; memcpy(&v, &w, 4); return v; }

#define REV_MAGIC 0x00564552u                /* "REV" + digit in the top byte */
#define REVISION(r) ((int)(((r) >> 24) - '0'))

enum { POOL_REQUEST_DETACH = 2, POOL_DETACHED = 3, POOL_REQUEST_ATTACH = 4, POOL_ATTACHED = 5 };
enum { EFFECT_ENABLED = 3, EFFECT_DISABLED = 4 };

/* AudioRendererParameter, as the game sends it (0x34 bytes) */
typedef struct {
    uint32_t sample_rate, sample_count, mix_buffers, sub_mixes, voices, sinks, effects, perf_frames;
    uint8_t voice_drop, reserved, device, execution_mode;
    uint32_t splitters, splitter_destinations, external_context_size;
    uint32_t revision;
} RendererParams;

#define MAX_CHANNELS 6
#define MIX_BUFFERS 24                      /* most buffers a mix can have */
#define MAX_SAMPLES 1024                    /* most samples per audio frame we accept */
#define UNUSED_MIX 0x7FFFFFFF
enum { FORMAT_PCM16 = 2, FORMAT_FLOAT = 5, FORMAT_ADPCM = 6 };
enum { SINK_DEVICE = 1 };

/* one wave buffer slot, as the game sent it */
typedef struct {
    uint64_t address, size, context;        /* context: what unpacking ADPCM needs to know at its start */
    uint32_t start, end, loop_start, loop_end;   /* in samples */
    int32_t loop_count;                     /* -1: forever */
    uint8_t loop, end_of_stream;
} WaveBuffer;

/* The server side of one voice: its parameters from the last update, which of its 4 wave
 * buffer slots hold unplayed samples, the slot being played and how far into it we are. */
enum { VOICE_STOPPED, VOICE_STARTED, VOICE_PAUSED };
typedef struct {
    uint8_t format;
    uint32_t channels, rate, mix;
    float pitch, volume, previous_volume;   /* (the volume goes there from the previous one within a frame) */
    uint64_t coefficients;                  /* ADPCM: 8 pairs of factors */
    int32_t resources[MAX_CHANNELS];        /* each channel's channel resource */
    WaveBuffer wb[4];
    uint8_t valid[4];
    int state, index, loops;                /* loops: times the current slot has looped */
    uint32_t offset;                        /* samples into the current slot */
    uint64_t played;
    uint32_t consumed;
    uint8_t pred_scale;                     /* unpacking ADPCM: which pair << 4 | scale, last 2 samples */
    int16_t history[2];
    float last[2][MAX_CHANNELS];            /* the two samples of the sound that we are between */
    uint64_t fraction;                      /* how far between them, 1 << 32: the whole way */
    struct { uint8_t on; float b[3], a[2]; } biquad[2];    /* the voice's 2 filters (EQ: games quieten */
    float biquad_state[2][MAX_CHANNELS][2];                /* and muffle distant sounds with them) */
    uint8_t leaving;                        /* the game has given the voice back: silent after the next frame (ZLAU) */
    uint8_t dry;                            /* it has run out of samples in the middle of its sound (ZLAU) */
    struct { uint64_t since, asked, got, silent, address; uint32_t buffers, holes, paused, hole_samples; float loudest; uint8_t on, endless, ended; } told;    /* (ZLAU_HEARD) */
} Voice;

typedef struct {
    int used;
    uint32_t buffers;
    uint32_t destination;
    float volume;
    uint32_t filled;                        /* (ZLAU) so many of its buffers may hold something else than zeros */
    float matrix[MIX_BUFFERS * MIX_BUFFERS];      /* [from * 24 + to] */
} Mix;

typedef struct {
    RendererParams p;
    uint32_t pools;
    uint32_t *pool_state;
    Voice *voices;
    float (*resources)[MIX_BUFFERS];        /* voice channel resources: volume into each mix buffer */
    Mix *mixes;                             /* p.sub_mixes + 1; mix 0 is the final mix */
    uint32_t nmixes;
    float *buffers;                         /* every mix's buffers: 24 x sample_count each */
    uint8_t sink_inputs[MAX_CHANNELS];      /* the device sink: which final mix buffers to play */
    uint32_t sink_input_count;
    int downmix;                            /* the game's own factors to make 2 speakers of 6 */
    float downmix_coefficients[4];
    uint64_t elapsed_frames;
    int running;
    KEvent *event;
} Renderer;

/* ---- audio outputs (audout:u): queued buffers of PCM16 samples, played, then released ---- */
#define OUT_QUEUE 32
typedef struct {
    uint32_t sample_rate, channels;
    int running;
    struct { uint64_t tag, data, frames; } queue[OUT_QUEUE];   /* appended, not yet played */
    int queued;
    uint64_t released[OUT_QUEUE];                         /* played, not yet collected */
    int n_released;
    uint64_t played_frames, position;                     /* position: in the front buffer */
    KEvent *event;
    uint64_t silent;                                      /* sample frames that had nothing to play, after the first sound (ZLAU) */
    uint32_t gaps;                                        /* how many times it ran out */
    int ran_out;
} AudioOut;

#define MAX_RENDERERS 4
#define MAX_OUTS 4
static Renderer *renderers[MAX_RENDERERS];
static AudioOut *outs[MAX_OUTS];
static OsMutex renderers_lock = OS_MUTEX_INIT;

/* Advance by `frames` sample frames; with `mix`, also add the samples to it (stereo, 48 kHz). */
static void play_out(AudioOut *o, uint64_t frames, float (*mix)[2]) {
    int released = 0;
    uint32_t channels = o->channels ? o->channels : 2;
    if (o->sample_rate != 48000) mix = NULL;             /* (only movies use this, at 48 kHz) */
    while (o->queued && frames) {
        uint64_t left = o->queue[0].frames - o->position, n = frames < left ? frames : left;
        const int16_t *s = mix ? ipc_guest_ptr(o->queue[0].data, o->queue[0].frames * channels * 2) : NULL;
        for (uint64_t i = 0; s && i < n; i++, mix++) {
            const uint8_t *f = (const uint8_t *)(s + (o->position + i) * channels);
            (*mix)[0] += (int16_t)le_ld16(f);
            (*mix)[1] += (int16_t)le_ld16(f + 2 * (channels > 1));
        }
        o->position += n;
        o->played_frames += n;
        frames -= n;
        if (o->position == o->queue[0].frames) {
            if (o->n_released < OUT_QUEUE) o->released[o->n_released++] = o->queue[0].tag;
            memmove(o->queue, o->queue + 1, --o->queued * sizeof o->queue[0]);
            o->position = 0;
            released = 1;
        }
    }
    if (frames && o->played_frames) {
        o->silent += frames;
        if (!o->ran_out) { o->gaps++; if (heard_on()) printf("heard: a movie's sound ran out [%u] %u ms, after %u ms of it\n", (unsigned)nvn_frame_count(), (unsigned)(os_now_ns() / 1000000), (unsigned)(o->played_frames / 48)); }
    }
    o->ran_out = frames != 0;
    if (released) kevent_signal(o->event);
}

/* ---- the speakers (sound.h), and ZLAU_AUDIO_WAV ---- */
#define OUT_FRAMES 240                      /* 5 ms at 48 kHz */
static FILE *wav;
static uint32_t wav_bytes;

static void wav_header(void) {
    uint32_t h[11] = { 0x46464952, 36 + wav_bytes, 0x45564157, 0x20746D66, 16, 0x00020001, 48000, 48000 * 4,
                       0x00100004, 0x61746164, wav_bytes };      /* RIFF, WAVE, fmt: PCM stereo 16-bit, data */
    uint8_t b[44];
    for (int k = 0; k < 11; k++) le_st32(b + 4 * k, h[k]);
    fseek(wav, 0, SEEK_SET);
    fwrite(b, 1, 44, wav);
    fseek(wav, 0, SEEK_END);
}

/* The game's mix is quiet (the music about 33 dB below the loudest possible, its peaks 15 dB), so it is made louder
 * by LAA_VOLUME (3 unless set, about +10 dB); above 3/4 of the loudest, peaks are rounded
 * off instead of being cut. Returns what sound_write does. */
static void audio_keep(const int16_t *pcm);
static int output_write(float (*mix)[2]) {
    static float gain = -1;
    if (gain < 0) {
        gain = getenv("LAA_VOLUME") ? strtof(getenv("LAA_VOLUME"), NULL) : 3.0f;
        if (!(gain >= 0 && gain <= 100)) gain = 3.0f;
        const char *path = getenv("ZLAU_AUDIO_WAV");
        if (path && (wav = fopen(path, "wb"))) wav_header();
    }
    int16_t pcm[OUT_FRAMES * 2];
    for (int i = 0; i < OUT_FRAMES * 2; i++) {
        float v = mix[i / 2][i % 2] * (gain / 32768.0f), a = fabsf(v);
        if (a > 0.75f) v = copysignf(0.75f + 0.25f * tanhf((a - 0.75f) / 0.25f), v);
        pcm[i] = (int16_t)(v * 32767.0f);
    }
    audio_keep(pcm);
    if (wav) {
        static uint8_t second[48000 * 4];                    /* (written once a second) */
        for (int i = 0; i < OUT_FRAMES * 2; i++) le_st16(second + wav_bytes % sizeof second + 2 * i, (uint16_t)pcm[i]);
        if ((wav_bytes += sizeof pcm) % sizeof second == 0) { fwrite(second, 1, sizeof second, wav); wav_header(); fflush(wav); }
    }
    return sound_write(pcm, OUT_FRAMES);
}

/* ZLAU_AUDIO_KEEP=seconds: the last seconds of what goes to the speakers stay in memory, for the
 * end of the test (writing them while the game runs would change what we want to hear) */
static uint8_t *kept;
static uint32_t kept_size;
static volatile uint32_t kept_in;
static void audio_keep(const int16_t *pcm) {
    static int asked;
    if (!asked++ && getenv("ZLAU_AUDIO_KEEP")) {
        kept_size = (uint32_t)atoi(getenv("ZLAU_AUDIO_KEEP")) * 48000 * 4;
        kept = malloc(44 + kept_size);
        printf("audio: %s the last %u KiB of sound\n", kept ? "keeping" : "NO ROOM for", (unsigned)(kept_size >> 10));
    }
    if (!kept || !kept_size) return;
    for (int i = 0; i < OUT_FRAMES * 2; i++) le_st16(kept + 44 + (kept_in + 2 * i) % kept_size, (uint16_t)pcm[i]);
    kept_in += OUT_FRAMES * 4;
}
/* As a WAV file, the oldest sample first. NULL: nothing was kept. */
uint8_t *audio_kept(uint32_t *size) {
    uint32_t in = kept_in, n = in < kept_size ? in : kept_size, from = in < kept_size ? 0 : in % kept_size;
    uint8_t *f = kept && n ? malloc(44 + n) : NULL;
    if (!f) return NULL;
    uint32_t h[11] = { 0x46464952, 36 + n, 0x45564157, 0x20746D66, 16, 0x00020001, 48000, 48000 * 4, 0x00100004, 0x61746164, n };
    for (int k = 0; k < 11; k++) le_st32(f + 4 * k, h[k]);
    memcpy(f + 44, kept + 44 + from, n - from);
    memcpy(f + 44 + n - from, kept + 44, from);
    *size = 44 + n;
    return f;
}

/* A voice whose next samples haven't come in time, though its sound isn't at its end (ZLAU_AUDIO_KEEP
 * counts them): heard as a hole, and many holes as a buzz. And how long the game left us without an update. */
static uint32_t dry_times, dry_samples, update_gap;
static uint64_t updated_at;

static void renderer_render(Renderer *r, float (*mix)[2]);

/* ---- the 5 ms frame timer: mixes all that is running, plays plain outputs, gives the signal ---- */
static void *frame_thread(void *arg) {
    (void)arg;
    sound_open();
    int64_t next = (int64_t)os_now_ns(), early = 0;          /* early: how much sooner or later than 5 ms, to keep step with the speakers */
    int stats = getenv("ZLAU_AUDIO_STATS") != NULL;          /* mixing time and voices, every 2 s */
    uint64_t busy = 0, longest = 0;
    unsigned frames = 0, voices = 0, audible = 0, behind = 0;
    for (;;) {
        next += 5000000 - early;
        os_sleep_until((uint64_t)next);
        if (kernel_wait_resumed() || (int64_t)os_now_ns() > next + 100000000) { next = (int64_t)os_now_ns(); behind++; }  /* (far behind: start again from now) */
        static float mix[OUT_FRAMES][2];
        memset(mix, 0, sizeof mix);
        uint64_t t0 = stats ? os_now_ns() : 0;
        os_lock(&renderers_lock);
        for (int k = 0; k < MAX_RENDERERS; k++) {
            Renderer *r = renderers[k];
            if (!r || !r->running) continue;
            r->elapsed_frames++;
            renderer_render(r, mix);
            kevent_signal(r->event);
            for (uint32_t v = 0; stats && v < r->p.voices; v++) {
                const Voice *x = &r->voices[v];
                if (x->state != VOICE_STARTED) continue;
                voices++;
                audible += x->valid[x->index] && (x->volume != 0 || x->previous_volume != 0);
            }
        }
        for (int k = 0; k < MAX_OUTS; k++)
            if (outs[k] && outs[k]->running) play_out(outs[k], outs[k]->sample_rate / 200, mix);   /* 5 ms */
        os_unlock(&renderers_lock);
        int waiting = output_write(mix);                     /* samples the speakers still have: 30 to 50 ms is right */
        early = waiting < 0 ? 0 : waiting < 1440 ? 100000 : waiting > 2400 ? -100000 : 0;
        static uint32_t ten;
        if (kept && ++ten % 2000 == 0) {                     /* every 10 s */
            printf("audio: voices ran dry %u times, %u samples missing; longest without an update %u us; %d samples waiting, %u times behind\n", (unsigned)dry_times, (unsigned)dry_samples,
                   (unsigned)update_gap, waiting, behind);
            dry_times = dry_samples = update_gap = 0;
        }
        if (stats) {
            uint64_t took = os_now_ns() - t0;
            busy += took;
            if (took > longest) longest = took;
            if (++frames == 400) {
                printf("audio: %u us mixing per 5 ms, at most %u; %.1f voices started, %.1f heard; %d samples waiting, %u times behind\n", (unsigned)(busy / frames / 1000),
                       (unsigned)(longest / 1000), (double)voices / frames, (double)audible / frames, waiting, behind);
                busy = longest = 0; frames = voices = audible = 0;
            }
        }
    }
    return NULL;
}

static void read_params(const IpcCall *call, RendererParams *p) {
    memset(p, 0, sizeof *p);
    uint32_t *head = &p->sample_rate, *tail = &p->splitters;
    for (int k = 0; k < 8; k++) head[k] = ipc_in32(call, 4 * k);
    for (int k = 0; k < 4; k++) tail[k] = ipc_in32(call, 0x24 + 4 * k);      /* (the 4 bytes between aren't used) */
}

/* The work buffer the game must lend us. We don't use it; this is an estimate, so the
 * game sets aside a realistic amount. */
static uint64_t work_buffer_size(const RendererParams *p) {
    uint64_t mixes = p->sub_mixes + 1, pools = p->effects + 4ull * p->voices;
    uint64_t size = 4ull * p->sample_count * (6 + p->mix_buffers);            /* mix buffers */
    size += 4ull * 160 * (6 + p->mix_buffers) * (p->sinks + p->sub_mixes);    /* upsampler */
    size += 0x400ull * p->voices + 0x940ull * mixes + 0x20ull * pools;        /* voices, mixes, pools */
    size += 0x100ull * p->splitters + 0xE0ull * p->splitter_destinations;
    size += 0x1000ull * (p->perf_frames + 1);                                 /* performance */
    return (size + 0x10000 + 0xFFF) & ~0xFFFull;
}

/* ---- IAudioRenderer ---- */
static void renderer_destroy(ServiceObject *self) {
    Renderer *r = self->state;
    os_lock(&renderers_lock);
    for (int k = 0; k < MAX_RENDERERS; k++) if (renderers[k] == r) renderers[k] = NULL;
    os_unlock(&renderers_lock);
    free(r->pool_state);
    free(r->voices);
    free(r->resources);
    free(r->mixes);
    free(r->buffers);
    free(r);
}

/* VoiceInParameter1 (0x170 bytes), the fields we use */
#define VOICE_IN_SIZE 0x170
enum { VIN_IS_NEW = 0x8, VIN_IN_USE = 0x9, VIN_PLAY_STATE = 0xA, VIN_SAMPLE_FORMAT = 0xB, VIN_SAMPLE_RATE = 0xC,
       VIN_CHANNELS = 0x18, VIN_PITCH = 0x1C, VIN_VOLUME = 0x20, VIN_BIQUADS = 0x24, VIN_DATA_SOURCE = 0x48, VIN_MIX_ID = 0x58,
       VIN_SPLITTER_ID = 0x5C, VIN_WAVE_BUFFERS = 0x60, VIN_CHANNEL_RESOURCES = 0x140, VIN_FLUSH_COUNT = 0x159 };
/* its 4 wave buffers, 0x38 bytes each */
enum { WB_SIZE = 0x38, WB_ADDRESS = 0x0, WB_BYTES = 0x8, WB_START = 0x10, WB_END = 0x14, WB_LOOP = 0x18,
       WB_END_OF_STREAM = 0x19, WB_SENT_TO_SERVER = 0x1A, WB_LOOP_COUNT = 0x1C, WB_CONTEXT = 0x20,
       WB_LOOP_START = 0x30, WB_LOOP_END = 0x34 };
/* VoiceChannelResourceInParameter (0x70): id, volume into each mix buffer, in use */
enum { RES_SIZE = 0x70, RES_MIX = 0x4, RES_IN_USE = 0x64 };
/* MixParameter (0x930); from REV7 only the changed mixes come, after a 0x20 header with their count */
enum { MIX_SIZE = 0x930, MIX_VOLUME = 0x0, MIX_BUFFER_COUNT = 0x8, MIX_IN_USE = 0xC, MIX_ID = 0x10,
       MIX_MATRIX = 0x24, MIX_DESTINATION = 0x924 };
/* SinkInParameter (0x140); a device sink: which final mix buffers it plays, how 6 become 2 */
enum { SINK_SIZE = 0x140, SINK_TYPE = 0x0, SINK_IN_USE = 0x1, SINK_INPUT_COUNT = 0x120, SINK_INPUTS = 0x124,
       SINK_DOWNMIX_ENABLED = 0x12B, SINK_DOWNMIX = 0x12C };

static void voice_finish_buffer(Voice *v) {          /* the current slot is done: move to the next */
    if (v->wb[v->index].end_of_stream) v->played = 0;
    v->valid[v->index] = 0;
    v->index = (v->index + 1) % 4;
    v->consumed++;
    v->offset = 0;
    v->loops = 0;
}

/* ZLAU_HEARD=1: a voice's sound is over: a line for the log. how: what ended it */
static void voice_tell(Voice *v, const char *how) {
    if (v->told.on) printf("heard: voice [%u] %u ms: format %u, %u Hz, %u channels, from %08x: %llu of %llu%s samples in %u buffers, %u ms, loudest %.3f, %u holes (%u samples), paused %u times, volume now %.3f: %s\n",
                           (unsigned)nvn_frame_count(), (unsigned)(v->told.since / 1000000), v->format, (unsigned)v->rate, (unsigned)v->channels, (unsigned)v->told.address,
                           (unsigned long long)v->told.got, (unsigned long long)v->told.asked, v->told.endless ? " (and on)" : "", (unsigned)v->told.buffers,
                           (unsigned)((os_now_ns() - v->told.since) / 1000000), (double)v->told.loudest, (unsigned)v->told.holes, (unsigned)v->told.hole_samples, (unsigned)v->told.paused, (double)v->volume, how);
    memset(&v->told, 0, sizeof v->told);
}

/* The game doesn't use this voice any more, perhaps in the middle of its sound: the Switch is silent then. We went on to the end of what was queued, from memory
 * that may hold something else by then, and for ever if the sound goes round and round. (Here it fades out in one last frame of 5 ms.) ZLAU_VOICES=0: as before. */
static void voice_given_back(Voice *v) {
    static int on = -1;
    if (on < 0) on = !getenv("ZLAU_VOICES") || atoi(getenv("ZLAU_VOICES"));
    if (!on || v->state == VOICE_STOPPED) return;
    if (v->state == VOICE_STARTED && v->valid[v->index] && v->volume != 0) { v->volume = 0; v->leaving = 1; }
    else if (!v->leaving) v->state = VOICE_STOPPED;
}

/* Take in one voice's parameters and newly appended wave buffers. */
static void voice_update(Voice *v, const uint8_t *in) {
    if (in[VIN_IS_NEW]) { if (v->told.on) voice_tell(v, v->valid[v->index] ? "REPLACED while playing" : "over"); memset(v, 0, sizeof *v); }
    v->format = in[VIN_SAMPLE_FORMAT];
    v->rate = le_ld32(in + VIN_SAMPLE_RATE);
    v->channels = le_ld32(in + VIN_CHANNELS);
    v->pitch = le_float(in + VIN_PITCH);
    v->volume = le_float(in + VIN_VOLUME);
    v->coefficients = le_ld64(in + VIN_DATA_SOURCE);
    v->mix = le_ld32(in + VIN_MIX_ID);
    for (int c = 0; c < MAX_CHANNELS; c++) v->resources[c] = (int32_t)le_ld32(in + VIN_CHANNEL_RESOURCES + 4 * c);
    if (v->channels < 1 || v->channels > MAX_CHANNELS) v->channels = 1;
    if (!(v->pitch > 0 && v->pitch < 16)) v->pitch = 1;                 /* also catches NaN */
    if (!(v->volume >= 0 && v->volume < 16)) v->volume = 0;
    /* BiquadFilterParameter (0xC): enable, -, s16 factors for what goes in [3], for what came out [2]; 16384 means 1 */
    for (int f = 0; f < 2; f++) {
        const uint8_t *q = in + VIN_BIQUADS + 0xC * f;
        int16_t num[3], den[2];
        for (int k = 0; k < 3; k++) num[k] = (int16_t)le_ld16(q + 2 + 2 * k);
        for (int k = 0; k < 2; k++) den[k] = (int16_t)le_ld16(q + 8 + 2 * k);
        if (q[0] && !v->biquad[f].on) memset(v->biquad_state[f], 0, sizeof v->biquad_state[f]);
        v->biquad[f].on = q[0];
        for (int k = 0; k < 3; k++) v->biquad[f].b[k] = num[k] / 16384.0f;
        for (int k = 0; k < 2; k++) v->biquad[f].a[k] = den[k] / 16384.0f;
    }
    for (int i = 0; i < 4; i++) {                     /* buffers the game appended since last time */
        const uint8_t *wb = in + VIN_WAVE_BUFFERS + WB_SIZE * i;
        if (wb[WB_SENT_TO_SERVER]) continue;
        WaveBuffer *b = &v->wb[i];
        b->address = le_ld64(wb + WB_ADDRESS);
        b->size = le_ld64(wb + WB_BYTES);
        b->start = le_ld32(wb + WB_START);
        b->end = le_ld32(wb + WB_END);
        b->loop_count = (int32_t)le_ld32(wb + WB_LOOP_COUNT);
        b->context = le_ld64(wb + WB_CONTEXT);
        b->loop_start = le_ld32(wb + WB_LOOP_START);
        b->loop_end = le_ld32(wb + WB_LOOP_END);
        b->loop = wb[WB_LOOP];
        b->end_of_stream = wb[WB_END_OF_STREAM];
        v->valid[i] = 1;
        if (heard_on()) {
            if (!v->told.on) { v->told.on = 1; v->told.since = os_now_ns(); v->told.address = b->address; }
            v->told.asked += b->end > b->start ? b->end - b->start : 0;
            v->told.buffers++;
            v->told.endless |= b->loop;
            v->told.ended = b->end_of_stream;
        }
    }
    if (v->told.on && in[VIN_PLAY_STATE] == 2 && v->state == VOICE_STARTED) v->told.paused++;
    if (v->told.on && in[VIN_PLAY_STATE] == 0 && v->volume > v->told.loudest) v->told.loudest = v->volume;
    for (int n = in[VIN_FLUSH_COUNT]; n > 0 && v->valid[v->index]; n--) voice_finish_buffer(v);

    switch (in[VIN_PLAY_STATE]) {                     /* 0 Start, 1 Stop, 2 Pause */
    case 0: v->state = VOICE_STARTED; break;
    case 2: v->state = VOICE_PAUSED; break;
    case 1:
        if (v->told.on) voice_tell(v, v->valid[v->index] ? "stopped by the game" : "over");
        if (v->state != VOICE_STOPPED) {              /* stopping drops every queued buffer */
            for (int i = 0; i < 4; i++)
                if (v->valid[i]) { v->valid[i] = 0; v->index = (v->index + 1) % 4; v->consumed++; }
            v->offset = 0;
            v->played = 0;
            v->loops = 0;
            v->fraction = 0;
            v->previous_volume = 0;
            memset(v->last, 0, sizeof v->last);
            v->state = VOICE_STOPPED;
        }
        break;
    }
}

/* Decode up to n samples of a wave buffer, from its sample s on, every channel, as 16-bit values in
 * floats, to out[channel][at...]. Returns how many there were. ADPCM comes in pieces of 8 bytes:
 * first (which pair << 4 | scale), then 14 numbers of 4 bits; each sample is its number << scale plus a
 * guess from the two before it (in steps of 1/2048). */
#define MAX_SOURCE 8192                     /* most source samples of one voice in one audio frame */
static float source[MAX_CHANNELS][MAX_SOURCE + 2];
static uint32_t decode(Voice *v, const WaveBuffer *b, uint32_t s, uint32_t n, uint32_t at) {
    const uint8_t *data = ipc_guest_ptr(b->address, b->size);
    if (!data) return 0;
    if (v->format == FORMAT_ADPCM) {
        const uint8_t *coefficients = ipc_guest_ptr(v->coefficients, 32);
        if (!coefficients) return 0;
        uint32_t done = 0;
        int32_t h0 = v->history[0], h1 = v->history[1];
        float *out = source[0] + at;
        while (done < n) {
            uint32_t k = (s + done) % 14, m = 14 - k < n - done ? 14 - k : n - done;
            uint64_t from = (uint64_t)((s + done) / 14) * 8;
            if (from + 1 + k / 2 >= b->size) break;
            while (from + 1 + (k + m - 1) / 2 >= b->size) m--;
            const uint8_t *p = data + from;
            if (k == 0) v->pred_scale = p[0];
            int predictor = v->pred_scale >> 4, scale = 2048 << (v->pred_scale & 15);
            int32_t c0 = predictor < 8 ? (int16_t)le_ld16(coefficients + 4 * predictor) : 0, c1 = predictor < 8 ? (int16_t)le_ld16(coefficients + 4 * predictor + 2) : 0;
            for (uint32_t j = k; j < k + m; j++) {
                int nibble = j & 1 ? (int8_t)(p[1 + j / 2] << 4) >> 4 : (int8_t)p[1 + j / 2] >> 4;
                int32_t value = (int32_t)(((int64_t)c0 * h0 + (int64_t)c1 * h1 + nibble * scale + 1024) >> 11);
                value = value < -32768 ? -32768 : value > 32767 ? 32767 : value;
                h1 = h0;
                h0 = value;
                *out++ = (float)value;
            }
            done += m;
        }
        v->history[0] = (int16_t)h0;
        v->history[1] = (int16_t)h1;
        return done;
    }
    uint32_t bytes = v->channels * (v->format == FORMAT_PCM16 ? 2 : 4);
    if (v->format != FORMAT_PCM16 && v->format != FORMAT_FLOAT) return 0;
    uint64_t have = b->size / bytes;
    if (s >= have) return 0;
    if (n > have - s) n = (uint32_t)(have - s);
    data += (size_t)s * bytes;
    for (uint32_t c = 0; c < v->channels; c++) {
        float *out = source[c] + at;
        if (v->format == FORMAT_PCM16) for (uint32_t i = 0; i < n; i++) out[i] = (int16_t)le_ld16(data + i * bytes + 2 * c);
        else for (uint32_t i = 0; i < n; i++) out[i] = le_float(data + i * bytes + 4 * c) * 32767.0f;
    }
    return n;
}

/* The voice's next n source samples from its wave buffers, to source[channel][2...]; silence when it has run out. */
static void voice_source(Voice *v, uint32_t n) {
    uint32_t at = 2, left = n;
    for (int empty = 0; left && v->valid[v->index] && empty < 4;) {
        WaveBuffer *b = &v->wb[v->index];
        uint32_t start = b->start, end = b->end;
        if (v->loops > 0 && b->loop_start && b->loop_end && b->loop_start <= b->loop_end) {   /* (later loops) */
            start = b->loop_start;
            end = b->loop_end;
        }
        if (v->offset == 0 && v->format == FORMAT_ADPCM && b->context) {      /* the decoder's state here */
            const uint8_t *context = ipc_guest_ptr(b->context, 6);
            if (context) {
                v->pred_scale = context[0];
                v->history[0] = (int16_t)le_ld16(context + 2);
                v->history[1] = (int16_t)le_ld16(context + 4);
            }
        }
        uint32_t have = end > start + v->offset ? end - start - v->offset : 0, take = have < left ? have : left;
        uint32_t got = take ? decode(v, b, start + v->offset, take, at) : 0;
        v->offset += got;
        v->played += got;
        v->told.got += got;
        at += got;
        left -= got;
        if (got && got == take && take < have) break;                        /* all we wanted */
        if (got) empty = 0; else empty++;
        v->offset = 0;
        if (got && got == take && b->loop) {
            v->loops++;
            if (b->loop_count >= 0 && v->loops > b->loop_count) voice_finish_buffer(v);
        } else {
            voice_finish_buffer(v);
        }
    }
    if (left && v->told.on && v->told.got && (!v->told.ended || v->told.buffers > 3) && !v->valid[v->index]) {      /* (in streamed music every buffer says that it is the last) */
        if (!v->dry) { v->told.holes++; if (v->told.holes < 4) printf("heard: HOLE [%u] %u ms: voice from %08x, %u Hz, volume %.3f, after %llu samples\n", (unsigned)nvn_frame_count(), (unsigned)(os_now_ns() / 1000000), (unsigned)v->told.address, (unsigned)v->rate, (double)v->volume, (unsigned long long)v->told.got); }
        v->told.hole_samples += left;
        if (!kept) v->dry = 1;
    }
    if (left && kept && v->played && !v->valid[v->index]) {          /* (played goes back to 0 at the end of a stream) */
        if (!v->dry) {
            dry_times++;
            static int told;
            if (told++ < 24) printf("audio: a voice has run dry: format %d, %u channels, %u Hz, volume %.3f, after %llu samples, %u buffers\n", v->format, (unsigned)v->channels,
                                    (unsigned)v->rate, (double)v->volume, (unsigned long long)v->played, (unsigned)v->consumed);
        }
        dry_samples += left;
        v->dry = 1;
    } else if (!left) v->dry = 0;
    for (uint32_t c = 0; left && c < v->channels; c++) memset(source[c] + at, 0, left * sizeof(float));
}

static bool old_way;                         /* (ZLAU_AUDIO_CHECK: everything cleared and mixed, silent or not) */
static float *mix_buffer(Renderer *r, uint32_t mix, uint32_t buffer) {
    return r->buffers + ((size_t)mix * MIX_BUFFERS + buffer) * r->p.sample_count;
}

/* A started voice with nothing queued whose last samples and filters are all zero makes only
 * silence: skipped (the game keeps ~96 voices started, ~13 with something to play; the rest
 * took most of the time here) */
static int voice_silent(const Voice *v) {
    if (v->valid[v->index]) return 0;
    for (uint32_t c = 0; c < v->channels && c < MAX_CHANNELS; c++) {
        if (v->last[0][c] != 0 || v->last[1][c] != 0) return 0;
        for (int f = 0; f < 2; f++) if (v->biquad_state[f][c][0] != 0 || v->biquad_state[f][c][1] != 0) return 0;
    }
    return 1;
}

/* Play one frame of a voice into its mix: from its own speed x pitch to 48 kHz
 * (in between two samples: a mix of both), the volume moving on from last frame's. */
static void voice_render(Renderer *r, Voice *v) {
    if (v->state != VOICE_STARTED || !v->rate) return;
    if (v->leaving) { v->leaving = 0; v->state = VOICE_STOPPED; }        /* (its last frame: from its volume down to nothing) */
    if (voice_silent(v)) { v->previous_volume = v->volume; return; }
    uint32_t n = r->p.sample_count, channels = v->channels;
    static float in[MAX_CHANNELS][MAX_SAMPLES];
    uint64_t step = (uint64_t)((double)v->rate * v->pitch / r->p.sample_rate * 4294967296.0), most = ((uint64_t)MAX_SOURCE << 32) / (n + 1);
    if (step > most) step = most;
    uint32_t used = (uint32_t)((v->fraction + (n - 1) * step) >> 32);
    for (uint32_t c = 0; c < channels; c++) { source[c][0] = v->last[0][c]; source[c][1] = v->last[1][c]; }
    voice_source(v, used);
    for (uint32_t c = 0; c < channels; c++) {
        const float *from = source[c];
        uint64_t at = v->fraction;
        if (step == 1ull << 32 && !(uint32_t)at) memcpy(in[c], from + (at >> 32), n * sizeof(float));
        else for (uint32_t i = 0; i < n; i++, at += step) {
            const float *p = from + (uint32_t)(at >> 32);
            in[c][i] = p[0] + (p[1] - p[0]) * ((float)(int32_t)((uint32_t)at >> 8) * (1.0f / 16777216));
        }
        v->last[0][c] = from[used];
        v->last[1][c] = from[used + 1];
    }
    v->fraction += n * step - ((uint64_t)used << 32);
    for (int f = 0; f < 2; f++) {                     /* the filters */
        if (!v->biquad[f].on) continue;
        const float *b = v->biquad[f].b, *a = v->biquad[f].a;
        for (uint32_t c = 0; c < channels; c++) {
            float *z = v->biquad_state[f][c];
            for (uint32_t i = 0; i < n; i++) {
                float x = in[c][i], y = x * b[0] + z[0];
                z[0] = x * b[1] + y * a[0] + z[1];
                z[1] = x * b[2] + y * a[1];
                in[c][i] = y;
            }
        }
    }
    float from = v->previous_volume, to = v->volume;
    v->previous_volume = to;
    if (v->mix >= r->nmixes || !r->mixes[v->mix].used) return;
    if (from == 0 && to == 0 && !old_way) return;                /* (ZLAU: it would add zeros) */
    Mix *m = &r->mixes[v->mix];
    if (m->filled < m->buffers) m->filled = m->buffers;
    for (uint32_t c = 0; c < channels; c++) {
        if (v->resources[c] < 0 || (uint32_t)v->resources[c] >= r->p.voices) continue;
        const float *volumes = r->resources[v->resources[c]];
        for (uint32_t j = 0; j < m->buffers; j++) {
            if (volumes[j] == 0) continue;
            float *out = mix_buffer(r, v->mix, j), a = from * volumes[j], d = (to - from) * volumes[j] / (float)n;
            for (uint32_t i = 0; i < n; i++) out[i] += in[c][i] * (a + d * (float)i);
        }
    }
}

/* One audio frame of a renderer, added to `out` (stereo, 48 kHz). */
static void render_frame(Renderer *r, float (*out)[2]) {
    uint32_t n = r->p.sample_count;
    // (ZLAU: only what was written to the last time: clearing all of them was most of this thread's work on the Wii U)
    for (uint32_t k = 0; k < r->nmixes; k++) {
        if (old_way) memset(mix_buffer(r, k, 0), 0, (size_t)MIX_BUFFERS * n * sizeof *r->buffers);
        else if (r->mixes[k].filled) memset(mix_buffer(r, k, 0), 0, (size_t)r->mixes[k].filled * n * sizeof *r->buffers);
        r->mixes[k].filled = 0;
    }
    static int check = -1;                           /* (ZLAU_AUDIO_CHECK=1: is everything zero now, as if all had been cleared?) */
    if (check < 0) check = getenv("ZLAU_AUDIO_CHECK") != NULL;
    if (check && !old_way) {
        static unsigned rounds, wrong;
        const uint32_t *w = (const uint32_t *)r->buffers;
        for (size_t k = 0; k < (size_t)r->nmixes * MIX_BUFFERS * n; k++) if (w[k] << 1) { wrong++; break; }
        if (++rounds % 1000 == 0) printf("audio: buffers looked at %u times, not all zero %u times (%u mixes)\n", rounds, wrong, (unsigned)r->nmixes);
    }
    for (uint32_t k = 0; k < r->p.voices; k++) voice_render(r, &r->voices[k]);
    /* sub-mixes into their destinations, the ones furthest from the final mix first */
    int depth[r->nmixes], deepest = 0;
    for (uint32_t k = 0; k < r->nmixes; k++) {
        uint32_t m = k;
        depth[k] = 0;
        while (m != 0 && m < r->nmixes && r->mixes[m].used && depth[k] <= (int)r->nmixes) { m = r->mixes[m].destination; depth[k]++; }
        if (m != 0) depth[k] = -1;                   /* (goes nowhere) */
        if (depth[k] > deepest) deepest = depth[k];
    }
    for (int d = deepest; d >= 1; d--) {
        for (uint32_t k = 0; k < r->nmixes; k++) {
            if (depth[k] != d || (!r->mixes[k].filled && !old_way)) continue;                 /* (ZLAU: an empty one adds nothing) */
            const Mix *m = &r->mixes[k];
            Mix *to = &r->mixes[m->destination];
            if (to->filled < to->buffers) to->filled = to->buffers;
            for (uint32_t i = 0; i < m->buffers; i++)
                for (uint32_t j = 0; j < to->buffers; j++) {
                    float volume = m->volume * m->matrix[i * MIX_BUFFERS + j];
                    if (volume == 0) continue;
                    const float *src = mix_buffer(r, k, i);
                    float *dst = mix_buffer(r, m->destination, j);
                    for (uint32_t s = 0; s < n; s++) dst[s] += src[s] * volume;
                }
        }
    }
    if (!r->mixes[0].used || r->p.sample_rate != 48000 || n != OUT_FRAMES) return;   /* (other rates: silent) */
    /* the device sink: final mix buffers -> speakers */
    float volume = r->mixes[0].volume;
    const uint8_t *input = r->sink_inputs;
    uint32_t count = r->sink_input_count ? r->sink_input_count : 2;
    static const uint8_t stereo[MAX_CHANNELS] = { 0, 1, 2, 3, 4, 5 };
    if (!r->sink_input_count) input = stereo;
    const float *buf[MAX_CHANNELS];
    for (uint32_t c = 0; c < MAX_CHANNELS; c++)
        buf[c] = mix_buffer(r, 0, input[c < count ? c : 0] < r->mixes[0].buffers ? input[c < count ? c : 0] : 0);
    if (count >= 6) {                                /* 6 speakers -> 2: front, centre, bass, back */
        static const float standard[4] = { 1.0f, 0.707f, 0.251f, 0.707f };
        const float *k = r->downmix ? r->downmix_coefficients : standard;
        for (uint32_t s = 0; s < n; s++) {
            float shared = k[1] * buf[2][s] + k[2] * buf[3][s];
            out[s][0] += volume * (k[0] * buf[0][s] + shared + k[3] * buf[4][s]);
            out[s][1] += volume * (k[0] * buf[1][s] + shared + k[3] * buf[5][s]);
        }
    } else {
        for (uint32_t s = 0; s < n; s++) {
            out[s][0] += volume * buf[0][s];
            out[s][1] += volume * buf[count > 1][s];
        }
    }
}

/* ZLAU_AUDIO_CHECK=1: each frame is made twice from the same voices, with all the work and without what makes no sound, and compared bit by bit */
static void renderer_render(Renderer *r, float (*out)[2]) {
    static int check = -1;
    if (check < 0) check = getenv("ZLAU_AUDIO_CHECK") != NULL;
    size_t nv = r->p.voices * sizeof *r->voices, nb = (size_t)r->nmixes * MIX_BUFFERS * (r->p.sample_count + 1) * sizeof *r->buffers;
    void *voices = check ? malloc(nv) : NULL, *after = check ? malloc(nv) : NULL;
    float *spare = check ? malloc(nb) : NULL;
    if (!voices || !after || !spare) { free(voices); free(after); free(spare); render_frame(r, out); return; }
    static float a[OUT_FRAMES][2], b[OUT_FRAMES][2];
    static unsigned frames, sounding, wrong, wrong_voices;
    memset(a, 0, sizeof a);
    memset(b, 0, sizeof b);
    uint32_t filled[r->nmixes];
    for (uint32_t k = 0; k < r->nmixes; k++) filled[k] = r->mixes[k].filled;
    memcpy(voices, r->voices, nv);
    float *own = r->buffers;
    r->buffers = spare;
    old_way = true;
    render_frame(r, a);
    old_way = false;
    r->buffers = own;
    memcpy(after, r->voices, nv);
    memcpy(r->voices, voices, nv);
    for (uint32_t k = 0; k < r->nmixes; k++) r->mixes[k].filled = filled[k];
    render_frame(r, b);
    bool sound = false;
    for (int i = 0; i < OUT_FRAMES; i++) {
        for (int c = 0; c < 2; c++) { sound |= a[i][c] != 0; if (a[i][c] != b[i][c]) wrong++; out[i][c] += b[i][c]; }
    }
    if (memcmp(after, r->voices, nv)) wrong_voices++;
    sounding += sound;
    if (++frames % 1000 == 0) printf("audio: %u frames made both ways, %u with sound: %u samples differ, voices differ in %u\n", frames, sounding, wrong, wrong_voices);
    free(voices); free(after); free(spare);
}

/* Mix and sink parameters (the parts of the update only the mixing needs) */
static void update_mixes(Renderer *r, const uint8_t *in, uint32_t size) {
    uint32_t count = size / MIX_SIZE, dirty_only = 0;
    if (size >= 0x20 && (size - 0x20) % MIX_SIZE == 0) {
        uint32_t c;
        c = le_ld32(in + 4);
        if (c == (size - 0x20) / MIX_SIZE) { dirty_only = 1; count = c; in += 0x20; }
    }
    for (uint32_t k = 0; k < count; k++) {
        const uint8_t *m = in + (uint64_t)MIX_SIZE * k;
        uint32_t id = k;
        if (dirty_only) id = le_ld32(m + MIX_ID);
        if (id >= r->nmixes) continue;
        Mix *x = &r->mixes[id];
        x->used = m[MIX_IN_USE];
        x->volume = le_float(m + MIX_VOLUME);
        x->buffers = le_ld32(m + MIX_BUFFER_COUNT);
        x->destination = le_ld32(m + MIX_DESTINATION);
        for (int i = 0; i < MIX_BUFFERS * MIX_BUFFERS; i++) x->matrix[i] = le_float(m + MIX_MATRIX + 4 * i);
        if (x->buffers > MIX_BUFFERS) x->buffers = MIX_BUFFERS;
        if (!(x->volume >= 0 && x->volume < 16)) x->volume = 0;
    }
}

static void update_sinks(Renderer *r, const uint8_t *in, uint32_t size) {
    for (uint32_t k = 0; k < size / SINK_SIZE; k++) {
        const uint8_t *s = in + (uint64_t)SINK_SIZE * k;
        if (s[SINK_TYPE] != SINK_DEVICE || !s[SINK_IN_USE]) continue;
        r->sink_input_count = le_ld32(s + SINK_INPUT_COUNT);
        if (r->sink_input_count > MAX_CHANNELS) r->sink_input_count = MAX_CHANNELS;
        memcpy(r->sink_inputs, s + SINK_INPUTS, MAX_CHANNELS);
        r->downmix = s[SINK_DOWNMIX_ENABLED];
        for (int i = 0; i < 4; i++) r->downmix_coefficients[i] = le_float(s + SINK_DOWNMIX + 4 * i);
        return;
    }
}

static void request_update(Renderer *r, IpcCall *call) {
    IpcBuffer ib = ipc_in_buffer(call, 0), ob = ipc_out_buffer(call, 0);
    const uint8_t *in = ipc_guest_ptr(ib.addr, ib.size);
    uint8_t *out = ipc_guest_ptr(ob.addr, ob.size);
    if (!in || !out || ib.size < 0x40) { call->result = MAKE_RESULT(153, 41); return; }
    /* UpdateDataHeader: version, then the size of each part: behaviour, pools, voices, voice
     * channel resources, effects, mixes, sinks, performance, splitters, renderer info... total.
     * The parts come in the order behaviour, pools, resources, voices, effects, splitters,
     * mixes, sinks, performance. */
    uint32_t hdr[16];
    for (int k = 0; k < 16; k++) hdr[k] = le_ld32(in + 4 * k);
    uint32_t revision = hdr[0];
    int rev = REVISION(revision);
    uint64_t at = 0x40 + hdr[1];           /* skip header, behaviour */
    const uint8_t *pools_in = in + at;
    const uint8_t *resources_in = in + at + hdr[2];
    const uint8_t *voices_in = resources_in + hdr[4];
    const uint8_t *effects_in = voices_in + hdr[3];
    const uint8_t *mixes_in = effects_in + hdr[5] + hdr[9];
    const uint8_t *sinks_in = mixes_in + hdr[6];
    uint32_t effect_in_size = r->p.effects ? hdr[5] / r->p.effects : 0;

    uint32_t effect_out_size = rev >= 9 ? 0x90 : 0x10;
    uint64_t total = 0x40 + 0x10ull * r->pools + 0x10ull * r->p.voices + (uint64_t)effect_out_size * r->p.effects +
                     0x20ull * r->p.sinks + 0x10 + 0xB0 + (rev >= 5 ? 0x10 : 0);
    uint64_t in_total = 0x40ull + hdr[1] + hdr[2] + hdr[3] + hdr[4] + hdr[5] + hdr[6] + hdr[7] + hdr[9];
    if (total > ob.size || in_total > ib.size) {
        fprintf(stderr, "audren: update buffers too small (need 0x%llx/0x%llx, have 0x%llx/0x%llx)\n",
                (unsigned long long)in_total, (unsigned long long)total, (unsigned long long)ib.size,
                (unsigned long long)ob.size);
        call->result = MAKE_RESULT(153, 41);
        return;
    }
    if (kept || heard_on()) {
        uint64_t now = os_now_ns();
        if (heard_on() && updated_at && now - updated_at > 30000000) printf("heard: no word from the game's sound thread for %u ms [%u]\n", (unsigned)((now - updated_at) / 1000000), (unsigned)nvn_frame_count());
        if (updated_at && (now - updated_at) / 1000 > update_gap) update_gap = (uint32_t)((now - updated_at) / 1000);
        updated_at = now;
    }
    memset(out, 0, total);
    uint8_t *o = out + 0x40;
    for (uint32_t k = 0; k < r->pools; k++, o += 0x10) {       /* memory pools */
        uint32_t state = le_ld32(pools_in + 0x20 * k + 0x10);
        if (state == POOL_REQUEST_ATTACH) r->pool_state[k] = POOL_ATTACHED;
        else if (state == POOL_REQUEST_DETACH) r->pool_state[k] = POOL_DETACHED;
        le_st32(o, r->pool_state[k]);
    }
    os_lock(&renderers_lock);
    for (uint32_t k = 0; k < hdr[4] / RES_SIZE; k++) {          /* voice channel resources */
        const uint8_t *res = resources_in + (uint64_t)RES_SIZE * k;
        uint32_t id = le_ld32(res);
        for (int i = 0; id < r->p.voices && res[RES_IN_USE] && i < MIX_BUFFERS; i++) r->resources[id][i] = le_float(res + RES_MIX + 4 * i);
    }
    update_mixes(r, mixes_in, hdr[6]);
    update_sinks(r, sinks_in, hdr[7]);
    uint32_t nvoices = hdr[3] / VOICE_IN_SIZE < r->p.voices ? hdr[3] / VOICE_IN_SIZE : r->p.voices;
    for (uint32_t k = 0; k < nvoices; k++) {                   /* voices: samples, buffers played */
        const uint8_t *vin = voices_in + (uint64_t)VOICE_IN_SIZE * k;
        if (!vin[VIN_IN_USE]) {
            if (r->voices[k].told.on) voice_tell(&r->voices[k], r->voices[k].valid[r->voices[k].index] ? "GIVEN BACK while playing" : "over");
            voice_given_back(&r->voices[k]);
            continue;
        }
        Voice *v = &r->voices[k];
        voice_update(v, vin);
        if (!vin[VIN_IS_NEW]) {
            le_st64(o + 0x10 * k, v->played);
            le_st32(o + 0x10 * k + 8, v->consumed);
        }
    }
    os_unlock(&renderers_lock);
    o += 0x10ull * r->p.voices;
    for (uint32_t k = 0; k < r->p.effects; k++, o += effect_out_size) {
        const uint8_t *e = effects_in + (uint64_t)effect_in_size * k;           /* type (0 none, 1 mixing, 2 to the game, 3 delay, 4 and 5 echo...), -, on */
        o[0] = e[2] ? EFFECT_ENABLED : EFFECT_DISABLED;
        static uint8_t was[64];
        if (heard_on() && k < 64 && e[2] != was[k]) {
            was[k] = e[2];
            printf("heard: effect %u of %u, kind %u, %s [%u], mix %u:", (unsigned)k, (unsigned)r->p.effects, e[0], e[2] ? "on (we don't do these)" : "off", (unsigned)nvn_frame_count(), (unsigned)le_ld32(e + 4));
            for (int i = 0; e[2] && i < 0x48; i += 4) printf(" %08x", (unsigned)le_ld32(e + 0x20 + i));
            printf("\n");
        }
    }
    o += 0x20ull * r->p.sinks + 0x10 + 0xB0;                   /* sinks, performance, error info */
    if (rev >= 5) le_st64(o, r->elapsed_frames);

    uint32_t out_hdr[16] = { 0 };
    out_hdr[0] = revision;
    out_hdr[1] = 0xB0;                                         /* behaviour = error info */
    out_hdr[2] = 0x10 * r->pools;
    out_hdr[3] = 0x10 * r->p.voices;
    out_hdr[5] = effect_out_size * r->p.effects;
    out_hdr[7] = 0x20 * r->p.sinks;
    out_hdr[8] = 0x10;                                         /* performance */
    out_hdr[10] = rev >= 5 ? 0x10 : 0;                         /* renderer info */
    out_hdr[15] = (uint32_t)total;
    for (int k = 0; k < 16; k++) le_st32(out + 4 * k, out_hdr[k]);
    kevent_clear(r->event);
}

static void renderer_dispatch(ServiceObject *self, IpcCall *call) {
    Renderer *r = self->state;
    switch (call->cmd) {
    case 0: ipc_out32(call, r->p.sample_rate); break;          /* GetSampleRate */
    case 1: ipc_out32(call, r->p.sample_count); break;         /* GetSampleCount */
    case 2: ipc_out32(call, r->p.mix_buffers); break;          /* GetMixBufferCount */
    case 3: ipc_out32(call, r->running ? 0 : 1); break;        /* GetState: 0 started, 1 stopped */
    case 4: case 10:                                           /* RequestUpdate(Auto) */
        request_update(r, call);
        break;
    case 5: r->running = 1; break;                             /* Start */
    case 6: r->running = 0; break;                             /* Stop */
    case 7:                                                    /* QuerySystemEvent */
        ipc_out_handle(call, kevent_readable_handle(r->event), 0);
        break;
    case 8: break;                                             /* SetRenderingTimeLimit */
    case 9: ipc_out32(call, 100); break;                       /* GetRenderingTimeLimit */
    default:
        ipc_unknown_command(self, call);
    }
}
static const ServiceType renderer_type = { "audren:IAudioRenderer", renderer_dispatch, renderer_destroy };

/* ---- IAudioDevice: the output device ("speaker") ---- */
static void device_name(IpcCall *call) {
    IpcBuffer b = ipc_out_buffer(call, 0);
    char *p = ipc_guest_ptr(b.addr, b.size);
    if (p && b.size >= 0x100) { memset(p, 0, 0x100); strcpy(p, "AudioTvOutput"); }
}

static void device_dispatch(ServiceObject *self, IpcCall *call) {
    switch (call->cmd) {
    case 0: case 6:                                            /* ListAudioDeviceName(Auto) -> count */
        device_name(call);
        ipc_out32(call, 1);
        break;
    case 1: case 7:                                            /* SetAudioDeviceOutputVolume(Auto) */
        break;
    case 2: case 8:                                            /* GetAudioDeviceOutputVolume(Auto) */
        ipc_out32(call, 0x3F800000);        /* 1.0 */
        break;
    case 3: case 10:                                           /* GetActiveAudioDeviceName(Auto) */
        device_name(call);
        break;
    case 4: case 11: case 12:                                  /* Query...Event */
        ipc_out_handle(call, kevent_readable_handle(kevent_new("audren: device event")), 0);
        break;
    case 5:                                                    /* GetActiveChannelCount */
        ipc_out32(call, 2);
        break;
    default:
        ipc_unknown_command(self, call);
    }
}
static const ServiceType device_type = { "audren:IAudioDevice", device_dispatch, NULL };

/* ---- audren:u ---- */
static void audren_dispatch(ServiceObject *self, IpcCall *call) {
    switch (call->cmd) {
    case 0: {                                                  /* OpenAudioRenderer(params, ...) */
        Renderer *r = calloc(1, sizeof *r);
        if (!r) exit(1);
        read_params(call, &r->p);
        r->pools = r->p.effects + 4 * r->p.voices;
        r->pool_state = calloc(r->pools + 1, sizeof *r->pool_state);
        r->voices = calloc(r->p.voices + 1, sizeof *r->voices);
        r->event = kevent_new("audren: renderer frame");
        r->resources = calloc(r->p.voices + 1, sizeof *r->resources);
        r->nmixes = r->p.sub_mixes + 1;
        r->mixes = calloc(r->nmixes, sizeof *r->mixes);
        if (r->p.sample_count > MAX_SAMPLES) r->p.sample_count = MAX_SAMPLES;
        if (!r->p.sample_count) r->p.sample_count = OUT_FRAMES;
        if (!r->p.sample_rate) r->p.sample_rate = 48000;
        r->buffers = calloc((size_t)r->nmixes * MIX_BUFFERS * (r->p.sample_count + 1), sizeof *r->buffers);
        if (!r->pool_state || !r->voices || !r->resources || !r->mixes || !r->buffers) exit(1);
        os_lock(&renderers_lock);
        int k = 0;
        while (k < MAX_RENDERERS && renderers[k]) k++;
        if (k < MAX_RENDERERS) renderers[k] = r;
        os_unlock(&renderers_lock);
        if (k == MAX_RENDERERS) { fprintf(stderr, "audren: too many renderers\n"); exit(1); }
        if (ipc_trace)
            fprintf(stderr, "audren: open REV%d, %u Hz, %u voices, %u effects, %u sinks, %u mix buffers\n",
                    REVISION(r->p.revision), r->p.sample_rate, r->p.voices, r->p.effects, r->p.sinks, r->p.mix_buffers);
        ipc_out_object(call, ipc_new_object(&renderer_type, r));
        break;
    }
    case 1: {                                                  /* GetWorkBufferSize(params) -> u64 */
        RendererParams p;
        read_params(call, &p);
        ipc_out64(call, work_buffer_size(&p));
        break;
    }
    case 2: case 4:                                            /* GetAudioDeviceService(WithRevisionInfo) */
        ipc_out_object(call, ipc_new_object(&device_type, NULL));
        break;
    default:
        ipc_unknown_command(self, call);
    }
}
static const ServiceType audren_type = { "audren:u", audren_dispatch, NULL };

ServiceObject *service_audren_create(void) {
    static int started;
    if (!started) {
        started = 1;
        os_thread_start(frame_thread, NULL, 64 << 10, 10, 2, "audio");
    }
    return ipc_new_object(&audren_type, NULL);
}

/* ---- IAudioOut ---- */
static void out_destroy(ServiceObject *self) {
    const AudioOut *o = self->state;
    if (o->played_frames) printf("audio: a movie's sound ran out %u times, %u ms of silence in %u ms\n", (unsigned)o->gaps, (unsigned)(o->silent / 48), (unsigned)((o->played_frames + o->silent) / 48));
    os_lock(&renderers_lock);
    for (int k = 0; k < MAX_OUTS; k++) if (outs[k] == self->state) outs[k] = NULL;
    os_unlock(&renderers_lock);
    free(self->state);
}

static void out_dispatch(ServiceObject *self, IpcCall *call) {
    AudioOut *o = self->state;
    os_lock(&renderers_lock);
    switch (call->cmd) {
    case 0: ipc_out32(call, o->running ? 0 : 1); break;      /* GetAudioOutState: 0 started, 1 stopped */
    case 1: o->running = 1; break;                           /* Start */
    case 2: o->running = 0; break;                           /* Stop */
    case 3: case 7: {                                        /* AppendAudioOutBuffer(Auto)(tag, buffer info) */
        /* AudioOutBuffer: next, sample buffer, capacity, size (bytes), offset */
        IpcBuffer b = ipc_in_buffer(call, 0);
        const uint8_t *p = ipc_guest_ptr(b.addr, 0x28);
        uint64_t size = 0, data = 0;
        if (p && b.size >= 0x28) { data = le_ld64(p + 0x8); size = le_ld64(p + 0x18); }
        if (o->queued == OUT_QUEUE) { call->result = MAKE_RESULT(153, 8); break; }
        o->queue[o->queued].tag = ipc_in64(call, 0);
        o->queue[o->queued].data = data;
        o->queue[o->queued].frames = size / (2 * (o->channels ? o->channels : 2));   /* 16-bit samples */
        if (o->queue[o->queued].frames == 0) o->queue[o->queued].frames = 1;
        o->queued++;
        break;
    }
    case 4:                                                  /* RegisterBufferEvent */
        ipc_out_handle(call, kevent_readable_handle(o->event), 0);
        break;
    case 5: case 8: {                                        /* GetReleasedAudioOutBuffers(Auto) -> count, tags */
        IpcBuffer b = ipc_out_buffer(call, 0);
        uint8_t *p = ipc_guest_ptr(b.addr, b.size);
        uint32_t n = 0;
        while (p && n < (uint32_t)o->n_released && (n + 1) * 8 <= b.size) { le_st64(p + 8 * n, o->released[n]); n++; }
        memmove(o->released, o->released + n, (o->n_released - n) * sizeof *o->released);
        o->n_released -= (int)n;
        if (p && (n + 1) * 8 <= b.size) memset(p + 8 * n, 0, 8);
        ipc_out32(call, n);
        if (!o->n_released) kevent_clear(o->event);
        break;
    }
    case 6: {                                                /* ContainsAudioOutBuffer(tag) -> bool */
        uint64_t tag = ipc_in64(call, 0);
        uint32_t found = 0;
        for (int k = 0; k < o->queued; k++) found |= o->queue[k].tag == tag;
        ipc_out32(call, found);
        break;
    }
    case 9: ipc_out32(call, (uint32_t)o->queued); break;     /* GetAudioOutBufferCount */
    case 10: ipc_out64(call, o->played_frames); break;       /* GetAudioOutPlayedSampleCount */
    case 11:                                                 /* FlushAudioOutBuffers -> bool */
        play_out(o, ~0ull >> 1, NULL);
        ipc_out32(call, 1);
        break;
    case 12: break;                                          /* SetAudioOutVolume */
    case 13: ipc_out32(call, 0x3F800000); break;   /* GetAudioOutVolume */
    default:
        os_unlock(&renderers_lock);
        ipc_unknown_command(self, call);
    }
    os_unlock(&renderers_lock);
}
static const ServiceType out_type = { "audout:IAudioOut", out_dispatch, out_destroy };

/* ---- audout:u ---- */
static void audout_dispatch(ServiceObject *self, IpcCall *call) {
    switch (call->cmd) {
    case 0: case 2: {                                        /* ListAudioOuts(Auto) -> count, names */
        IpcBuffer b = ipc_out_buffer(call, 0);
        char *p = ipc_guest_ptr(b.addr, b.size);
        if (p && b.size >= 0x100) { memset(p, 0, 0x100); strcpy(p, "DeviceOut"); }
        ipc_out32(call, 1);
        break;
    }
    case 1: case 3: {                                        /* OpenAudioOut(Auto)(rate, channels, aruid; name) */
        AudioOut *o = calloc(1, sizeof *o);
        if (!o) exit(1);
        o->sample_rate = ipc_in32(call, 0) ? ipc_in32(call, 0) : 48000;
        o->channels = (ipc_in32(call, 4) & 0xFFFF) ? (ipc_in32(call, 4) & 0xFFFF) : 2;
        o->event = kevent_new("audout: buffer released");
        os_lock(&renderers_lock);
        int k = 0;
        while (k < MAX_OUTS && outs[k]) k++;
        if (k < MAX_OUTS) outs[k] = o;
        os_unlock(&renderers_lock);
        if (k == MAX_OUTS) { fprintf(stderr, "audout: too many outputs\n"); exit(1); }
        IpcBuffer b = ipc_out_buffer(call, 0);               /* the device name actually opened */
        char *p = ipc_guest_ptr(b.addr, b.size);
        if (p && b.size >= 0x100) { memset(p, 0, 0x100); strcpy(p, "DeviceOut"); }
        ipc_out32(call, o->sample_rate);                     /* AudioOutParams: rate, channels, */
        ipc_out32(call, o->channels);                        /* format (2 = PCM 16-bit), state */
        ipc_out32(call, 2);
        ipc_out32(call, 1);
        ipc_out_object(call, ipc_new_object(&out_type, o));
        break;
    }
    default:
        ipc_unknown_command(self, call);
    }
}
static const ServiceType audout_type = { "audout:u", audout_dispatch, NULL };

ServiceObject *service_audout_create(void) {
    service_audren_create();                                 /* (starts the 5 ms timer if needed) */
    return ipc_new_object(&audout_type, NULL);
}
