// The pictures of the game's movies on the Wii U. Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#ifndef MOVIE_WIIU_H
#define MOVIE_WIIU_H
#include <stdbool.h>
#include <stdint.h>

typedef struct Movie Movie;
Movie *movie_open(const uint8_t *first, uint32_t size);     // by the first packet of the game's own file; NULL: we don't have it
bool movie_lends(void);                                     // memory is short: gives back what is kept for the next movie, if none plays
void movie_close(Movie *m);
int movie_decode(Movie *m, int64_t us);                     // the picture of that time -> a number for movie_show(), or -1. Good for six more
void movie_show(Movie *m, int picture, uint32_t texture);   // into the game's NVNtexture
#endif
