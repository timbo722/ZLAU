// What the game asks to hear, and what becomes of it. See heard.c.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
#include <stdint.h>
#include <stdbool.h>
bool heard_on(void);                        // ZLAU_HEARD=1
void heard_init(void);
void heard_read(const char *path, uint64_t at, uint64_t size, uint64_t began_ns);     // a piece of a sound file has been read
