// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
#include "nso_loader.h"
void links_init(const GameImage *img);
void links_first_use(void);         // the game's first call to another program file: all are looked up
void links_check(void);
