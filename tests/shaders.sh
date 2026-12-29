#!/bin/bash
# shaders.sh (inside WSL, after tools/m6/all.sh): the five tests of the shader tools, on Linux's own disk, where the shaders are.
# Needs GLM in build/m6/glm. Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
cd "$(dirname "$0")/.."; R=$PWD; W=~/zlau-m6; mkdir -p $W/tests $W/runtime/la/nvn $W/build/m6/compute
cp tests/*.py $W/tests/; cp tools/m6/*.py $W/tools/m6/; cp runtime/la/nvn/*.h $W/runtime/la/nvn/; cp build/m6/compute/compute_shaders.c $W/build/m6/compute/
[ -d $W/build/m6/glm ] || cp -r build/m6/glm $W/build/m6/
cd $W; for t in ${@:-cubes lamps compute halves lean}; do
  echo "== $t"
  case $t in
    cubes) python3 tests/test_cubes.py build/m6 | tail -4;;
    lamps) python3 tests/test_lamps.py build/m6 && bash build/m6/lamps/run.sh | tail -40;;
    compute) python3 tests/test_compute.py build/m6 && bash build/m6/compute/test/run.sh | tail -24;;
    halves) python3 tests/test_halves.py build/m6 --take300; bash build/m6/halves/run.sh > /tmp/zlau_halves.txt 2>&1; grep -c '^ok' /tmp/zlau_halves.txt; grep -v '^ok' /tmp/zlau_halves.txt | head -12;;
    lean) rm -rf build/m6/texts_*; for p in "--plain:plain" ":lean"; do PYTHONPATH=~/zlau-py python3 tools/m6/latte.py build/m6 glslcompiler ${p%%:*} --texts ${LEAN_PAIRS:-250} texts_${p##*:} | head -1; done
      python3 tests/test_lean.py build/m6 build/m6/texts_plain build/m6/texts_lean build/m6/leantest --take${LEAN_PAIRS:-300} --ends --finite; bash build/m6/leantest/run.sh $PWD/build/m6/glm;;
  esac
done
