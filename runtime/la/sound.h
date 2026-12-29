// The speakers: 16-bit stereo at 48 kHz. Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#ifndef SOUND_H
#define SOUND_H
#include <stdint.h>

#ifdef __WIIU__
void sound_open(void);
int sound_write(const int16_t *pcm, uint32_t n);        // left, right, ... -> samples that wait to be played, -1: there is no sound
void sound_close(void);
#else
static inline void sound_open(void) { }
static inline int sound_write(const int16_t *pcm, uint32_t n) { (void)pcm; (void)n; return -1; }
#endif
#endif
