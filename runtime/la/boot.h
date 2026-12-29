// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
// Load the program and start its main thread. overlay: a folder laid over romfs, or NULL. 0 on success.
int boot(const char *exefs, const char *romfs, const char *overlay);
