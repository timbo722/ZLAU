"""M4: write a Makefile that compiles the translated game code for one platform.

    objs.py <wiiu|ppc|x64> <gen dir as make sees it> <out dir>  <repo root as make sees it>

The objects contain translated game code: they stay in git-ignored folders (or in WSL's home).
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
"""
import os, sys
from pathlib import Path
kind, gen, out, root = sys.argv[1:5]
one = kind != 'wiiu'; kind = kind.replace('wiiu1', 'wiiu')
here = Path(gen) if Path(gen).exists() else None
CC = {'wiiu': '/opt/devkitpro/devkitPPC/bin/powerpc-eabi-gcc', 'ppc': 'powerpc-linux-gnu-gcc', 'x64': 'gcc'}[kind]
# the flags for ordinary code
COMMON = '-Os -ffp-contract=off -fdata-sections -fno-exceptions -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-jump-tables -w'
FL = {'wiiu': '-DESPRESSO -D__WIIU__ -mcpu=750 -meabi -mhard-float -mpowerpc-gfxopt -Wa,-m750cl -fno-if-conversion -fno-if-conversion2',
      'ppc': '-mcpu=750 -mhard-float -fno-pic -fno-pie -fno-if-conversion -fno-if-conversion2 -fno-stack-protector',
      'x64': '-O1 -fno-pic -fno-pie -mfma -fno-stack-protector -fcf-protection=none'}[kind]
FL += ' ' + os.environ.get('ZLAU_CFLAGS', '')              # (see tools/m5/wiiu.py)
# the busy functions, in the translator's fast form
HOT = '-O2 -fno-tree-pre -fno-math-errno -fno-trapping-math -frounding-math -fomit-frame-pointer'   # (rounding: or -(a * b) becomes -a * b: another sign if the result isn't a number)
# wiiu1: the Wii U build that is one program (M5); wiiu: a library for each part (M4)
srcs = sorted(p.relative_to(gen).as_posix() for p in Path(gen).rglob('*.c'))
rules = [f'CC={CC}', f'FL={COMMON} {FL} -I{root}/runtime/include', 'all: ' + ' '.join(s[:-2] + '.o' for s in srcs)]
for s in srcs:
    d = str(Path(s).parent)
    # each part's table has the same function name: tell them apart when they end up in one program
    name = f'-Dzlau_rpl_get_module=mod_{Path(d).name}' if s.endswith('_table.c') and one else ''
    rules.append(f'{s[:-2]}.o: {gen}/{s}\n\t@mkdir -p {d}\n\t@$(CC) $(FL) {HOT if '_hot_' in s else ''} {name} -I{gen}/{d} -c $< -o $@')
Path(out).mkdir(parents=True, exist_ok=True)
(Path(out) / 'Makefile').write_text('\n'.join(rules) + '\n', newline='\n')
print(len(srcs), 'files')
