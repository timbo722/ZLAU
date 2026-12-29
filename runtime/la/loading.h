// How far the game has come with loading, for the bar on the screen (nvn/gpu_wiiu.c) and the log.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
#include <stdint.h>
enum { LOAD_BEGIN, LOAD_PROGRAM, LOAD_LIST, LOAD_LINKS, LOAD_GAME, LOAD_DONE };
void loading_step(int step, uint32_t done, uint32_t of, const char *what);     // `what` has to stay where it is: it is read later. NULL: as it was
int loading_percent(void);                              // 0 to 99; 100 only when the game shows its first frame
void loading_text(char *to, uint32_t size);             // what it is doing now
