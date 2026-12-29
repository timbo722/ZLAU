#!/bin/bash
# tests/test_saves.c on the PC: every way to be switched off while saving. Run it under Linux or WSL; needs gcc. About a minute.
#   saves.sh                     all of it
#   saves.sh table PLAY [FS_C]   what each step leaves behind; FS_C: another fs.c, from before saves.c
# Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
cd "$(dirname "$0")/.."; o=$(mktemp -d /dev/shm/saves.XXXX); trap 'rm -rf "$o"' EXIT
W=; for f in open write fsync rename unlink mkdir rmdir ftruncate os_sleep_ns; do W="$W,--wrap=$f"; done
FL="-std=gnu11 -O1 -g -Wall -Wno-unused-result -Wno-format-truncation -Iruntime/la -Iruntime/la/services -Iruntime/include"
if [ "$1" = table ]; then
    if [ -n "$3" ]; then gcc $FL -DBEFORE "-DFS_C=\"$(realpath "$3")\"" -o "$o/t" tests/test_saves.c runtime/la/os_pc.c "-Wl$W" -lpthread || exit 1
    else gcc $FL -o "$o/t" tests/test_saves.c runtime/la/services/saves.c runtime/la/os_pc.c "-Wl$W" -lpthread || exit 1; fi
    "$o/t" "$o/w" "$2" 0 table; exit
fi
gcc $FL -o "$o/t" tests/test_saves.c runtime/la/services/saves.c runtime/la/os_pc.c "-Wl$W" -lpthread || exit 1
{ for seed in ${SEEDS:-0 1 2}; do for play in 0 1 2 3 4 5 6 7 8 9; do echo "$play $seed"; done; done; for play in 0 1 2 3 4; do echo "$play 0 failing"; done; } |
    xargs -P8 -L1 "$o/t" "$o/w" | sort > "$o/result"
cat "$o/result"; ! grep -q WRONG "$o/result" && [ "$(grep -c '^good' "$o/result")" -gt 0 ] && echo "ALL GOOD"
