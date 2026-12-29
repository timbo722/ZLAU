#!/bin/bash
# tests/test_tiles.c on the PC. Run it under Linux or WSL; needs gcc.
# Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
set -e
cd "$(dirname "$0")/.."; o=$(mktemp); trap 'rm -f "$o"' EXIT
gcc -std=gnu11 -O1 -Wall -Iruntime/la -Iruntime/la/nvn -Iruntime/include -o "$o" tests/test_tiles.c runtime/la/nvn/tiles.c && "$o"
