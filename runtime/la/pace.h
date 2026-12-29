// How many steps the game makes for each picture, beside the time that really passed. See pace.c.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
#include <stdint.h>
#include <stdbool.h>
void pace_init(void);
bool pace_wait(void);                       // sleeps until the picture's time; false: that is left to the caller
void pace_main_waits(uint64_t addr);        // the main thread is about to sleep on this address
void pace_present(uint32_t frame);          // a picture was handed over, and the waiting for its time is done: on the game's main thread
void pace_test(void);                       // ZLAU_TEST_SLOW: pictures that take as long as on the console
