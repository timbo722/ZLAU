// Functions of the game written again by hand (hand.c).   Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#ifndef HAND_H
#define HAND_H
extern int hand_ahead;
void hand_init(void);
void hand_report(void);                 // ZLAU_HAND=1 or check: what was done since the last time
#endif
