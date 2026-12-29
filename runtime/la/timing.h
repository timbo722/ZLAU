// The speed test (M5): a screen clock under our control, the main thread's CPU time per frame, and samples of what runs.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
#include <stdint.h>
#include <stdbool.h>
typedef struct { uint32_t frame; uint8_t updates, off; uint16_t rest_us10; uint32_t busy_us, waited_us, wall_us; } FrameTime;
bool timing_on(void);                       // ZLAU_TIMING=1
void timing_present(uint32_t frame);        // the end of a frame, on the game's main thread: ends its time, moves the screen clock
void timing_main_waits(uint64_t addr);
bool timing_vsync_quiet(uint64_t now_ns);   // is the real-time screen clock not wanted now?
const FrameTime *timing_get(uint32_t *n);   // all frames so far
int timing_updates(void);                   // updates in the frame now running
void timing_waited(const char *what, uint32_t where, uint64_t from);    // the main thread waited since then: ZLAU_WAITS=1 adds them up by kind and place, one and two updates apart
// ZLAU_TIMELINE=picture: from then on, until the list is full, when each of the game's threads falls asleep, is woken and runs again
typedef struct { uint32_t us, where; uint16_t thread; uint8_t kind, core; } ThreadNote;
enum { NOTE_SLEEPS = 1, NOTE_WOKEN, NOTE_RUNS, NOTE_PICTURE };   // where: the address it waits for; the thread that wakes it; -; picture * 4 + updates in it
#define TIMELINE_MAX 32768
extern volatile bool timeline_on;
void timeline_note(int kind, uint32_t thread, uint32_t where);
const ThreadNote *timeline_get(uint32_t *n);
void timing_big_read(int change);            // +1: one starts, -1: one ended
void timing_file_opened(void);             // a game file was opened: it is loading
void timing_summary(char *text, unsigned size); // one line: the results so far, or empty
#define TIMING_FRAMES 2400                   // timed frames; after them the function samples are taken
// ZLAU_AB=hand,copies,...: what each of these is worth. Among the timed frames every second stretch of 20 has one of them switched off, in turns.
#define TIMING_STRETCH 20
int timing_ab(const char *name);             // its number in the list, from 1; 0: not in it
extern volatile uint8_t timing_off;          // the number of the one that is off now; 0: none
#define AB_OFF(name) ({ static int ab_ = -1; if (ab_ < 0) ab_ = timing_ab(name); ab_ && ab_ == timing_off; })
#define TIMING_MAX 40000
