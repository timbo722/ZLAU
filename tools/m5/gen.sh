#!/bin/bash
# M5: translate the listed functions (after lists.py), all program files at once.   gen.sh <exefs of 1.0.1> [python]      (Git Bash, repo root)
# Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
X=$1; P=${2:-.venv/Scripts/python.exe}; O=build/m5; mkdir -p $O/gen
g() { $P recompiler/gen.py --profile tools/m5/hand.json --only-addrs $O/lists/$1.use --inline-addrs $O/lists/$1.hot --export-sym zlau_rpl_get_module $1 $X/$1 $2 $O/gen/$1 > $O/gen_$1.log 2>&1 || echo "$1 failed: $O/gen_$1.log"; }
g main 0x8004000 & g subsdk0 0x9cde000 & g subsdk1 0xa622000 & g sdk 0xad37000 &
$P recompiler/gen.py --export-sym zlau_rpl_get_module rtld $X/rtld 0x8000000 $O/gen/rtld > $O/gen_rtld.log 2>&1 || echo "rtld failed"
$P tools/m5/interpret.py $X $O/gen > $O/gen_interpret.log 2>&1 || echo "the interpreter's forms failed"
wait; $P tools/m5/atomics.py $O/gen $X; $P tools/m5/counts.py $O/gen
tail -qn1 $O/gen_*.log | cut -c1-110
