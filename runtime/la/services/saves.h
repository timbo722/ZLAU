// saves.h - the player's saves survive the console being switched off at any moment, and the game doesn't wait for the safe copy. How: see saves.c.
// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "os.h"

typedef struct Saves Saves;
extern OsMutex saves_lock;                       // held for all work on the saves. Whoever holds it never asks for the lock of the requests (ipc.c)

Saves *saves_open(const char *root);             // puts right what a sudden end left behind
bool saves_change(Saves *s, const char *path);   // before a file (full path) is made, written or deleted. false: don't change it
bool saves_ready(Saves *s, const char *path);    // before a file is opened to be changed: waits until its copy is made. false: it can't be made
void saves_spoiled(Saves *s, const char *path, bool yes);       // the card refused in the middle of it: no commit counts until this file is written from its beginning again, or deleted (no)
bool saves_renamed(Saves *s);                    // after a file was deleted or renamed: that is on the card before anything later
bool saves_changed(const Saves *s);              // since the last commit
bool saves_commit(Saves *s);                     // false: what was changed doesn't count
bool saves_settle(Saves *s);                     // waits until all copies are made; from then on they are the caller's
void saves_finish(void);                         // the program ends: the copy in the making gets a little time

// For tests: before each step that changes the card. ZLAU_TEST_STEP=ms: each takes that much longer. ZLAU_TEST_CUT=n: nothing more is changed from the
// n-th step on, counted from the first change, as if the console was switched off there.
void saves_step(const char *what);
bool saves_halves(void);                         // a test: what is written is written in two halves, to be cut in between
bool saves_put(int fd, const void *data, size_t size);          // write, all of it
