// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define ZLAU_SD "fs:/vol/external01/zlau"
void wiiu_ended(int code);
void os_stop_all(void);                       // os_wiiu.c: the game's threads stop, each at its next system call (takes 1.5 s)
extern volatile bool os_stopping;
void os_stop_here(void) __attribute__((noreturn));
// samples_wiiu.c: what each core was running, looked at 1,000 times a second
void samples_start(void);                    // on the game's main thread
const uint32_t *samples_get(uint32_t *words); // pairs: code address (top bit: a frame with two updates), return address
const uint32_t *stacks_get(uint32_t *words);  // ZLAU_STACKS=1: who called whom, see look_stack
void samples_stop(void);
void samples_report(void);
struct OSThread;
const char *os_host_name(const struct OSThread *t);
bool gmem_edges_ok(void);                      // memory_wiiu.c: nothing wrote just outside the game's memory
void os_plugins_behind(void);                 // the threads of Aroma's plugins wait for the game's (see os_wiiu.c)
void os_plugins_back(void);
void os_plugins_awake(void);                  // the one that was stopped (ZLAU_PAUSE) goes on
void os_plugins_look(void);
void os_memory(void);                         // to the log: our own memory and the threads' stacks
void os_each_thread(void (*f)(struct OSThread *t, const char *name));
void atomics_check(void);                      // check_wiiu.c: 64-bit numbers that all cores change at once, and how fast that is
void memory_check(void);                       // how long scattered memory takes
extern bool copy_lines;
void *copy_memory(void *to, const void *from, size_t n); // leaf.c: like memmove; if copy_lines is set, in its own way from 96 bytes on
// watch_wiiu.c: if the test hangs or crashes, what every thread was doing goes on the TV and the SD card
void watch_crashes(int test);                  // ZLAU_CRASH_TEST: 1: crash twice on purpose, 2: pretend to (Cemu)
void watch_start(const char *result, unsigned frames);
void frees_begin(void);                        // frees_wiiu.c: the game gives something back twice
void frees_say(void);                          // how many pieces were given out and back so far
void watch_tell_crashes(void);                 // each new crash to the log
void reads_say(void (*say)(const char *format, ...));               // reads_wiiu.c
void os_own_clock(bool on);                  // os_wiiu.c: waiting with a time limit goes by one alarm of ours, not by the system's
void names_start(void);                      // names_wiiu.c
bool waits_test(void);                       // waits_wiiu.c
void reads_start(void);
void reads_test(void);
bool shared_test(void);
bool clash_test(void);
bool small_test(void);
bool storm_test(void);
bool carry_test(void);                       // carry_wiiu.c
void carry_beside(void);
void watch_main_alive(void);
void watch_main_away(bool away);
void watch_stop(void);
void watch_closing(void);                     // the closing has begun: if it takes too long, the log says where (net_wiiu.c asks for that)
void watch_late(void);
bool screen_ours(void);                       // main_wiiu.c: may our own text be drawn on the TV? Only without the game's picture
extern const char *volatile saver_step;        // main_wiiu.c: what the thread that writes to the SD card is doing
extern volatile uint32_t saver_beat;            // when it was last seen, in seconds
extern struct OSThread saver_thread;
// ZLAU_HOLD=1: nothing of ours goes to the SD card while the game runs; it is written once the game has stopped. (A console froze at such a write.)
bool holding(void);
bool hold_file(const char *name, void *data, size_t size); // data: from malloc, ours from now on. False: no room (and freed)
bool hold_write(void);                        // all of them to the card, and the log
// net_wiiu.c: ZLAU_NET=1: the log, the freeze report and how things are, to a PC that asks
void net_start(void);
uint32_t log_peek(uint32_t *from, char *to, uint32_t size);      // a piece of the log; from is moved on if that part is gone
uint32_t watch_report(uint32_t *from, char *to, uint32_t size);
void watch_state(char *to, uint32_t size);
void gpu_ending(void);                        // nvn/gpu_wiiu.c: the game is being stopped: from here on the screen shows saver_step
struct OSThread *os_interrupted(uint32_t core); // the game thread that would be running on this core now, or NULL
