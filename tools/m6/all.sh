#!/bin/bash
# all.sh (inside WSL): every shader in the game to the Wii U's. Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
#     all.sh <romfs> <exefs> <CafeGLSL for Linux: glslcompiler> [convert | latte: only that part]
# With 17,000 pairs there are more than 100,000 small files, and WSL
# is very slow with those on the Windows disk. So the work is done on Linux's own disk (~/zlau-m6); pairs.json, latte.json, shaders.pak and compute/compute_shaders.c come back to build/m6.
# The converter (CREDITS.md) wants the Python modules lz4 and zstandard: installed, or unpacked in ~/zlau-py.
set -e; export PYTHONPATH=~/zlau-py
cd "$(dirname "$0")/../.."; R=$PWD; T=${ZLAU_NVN:?the folder with translate.c, see CREDITS.md}; W=~/zlau-m6; ROMFS=$(realpath "$1"); EXEFS=$(realpath "$2"); CC=$(realpath "$3"); PART=${4:-all}
mkdir -p $W/tools/m6 $W/build/m6 $W/external/switch-wiiu-recomp; cp tools/m6/*.py $W/tools/m6/; cp -r recompiler $W/; rm -rf $W/external/switch-wiiu-recomp/shaders
cp -r external/switch-wiiu-recomp/shaders $W/external/switch-wiiu-recomp/
if [ $PART != latte ]; then
  rm -rf $W/build/m6/{shaders,blobs,glsl}; mkdir -p $W/build/m6/shaders
  # A jump through a table can only go to the places in that table, if the table is found: it is looked for in the 32 instructions before the jump. In this
  # game it is often further away. Then every instruction becomes a place to jump to, which makes a shader very slow. So here it looks as far as needed.
  grep -q 'seen < 32;' $T/maxwell/translate.c; sed 's/seen < 32;/seen < 4096;/' $T/maxwell/translate.c > $W/translate.c
  gcc -O2 -w -I$T/maxwell -I$T external/switch-wiiu-recomp/shaders/maxwell_cli.c $W/translate.c -lm -o $W/build/m6/maxwell_cli
  cd $W; python3 tools/m6/all_shaders.py "$ROMFS" "$EXEFS" build/m6; python3 tools/m6/convert.py build/m6; python3 tools/m6/compute.py build/m6 $R/build/m6/compute/compute_shaders.c; cp build/m6/pairs.json $R/build/m6/
fi
if [ $PART != convert ]; then
  cp "$CC" $W/glslcompiler; chmod +x $W/glslcompiler; cd $W
  python3 tools/m6/latte.py build/m6 $W/glslcompiler; cp build/m6/latte.json build/m6/shaders.pak $R/build/m6/
fi
