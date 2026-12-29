"""Put the game's files into the folder for the SD card: one folder to copy instead of the 5.9 GB of the game.
    sdcard.py <folder with exefs and romfs> <changed files> <build/m5/sd> [<folder> ...]
Files that the second folder has are taken from there: stubs (tools/m6/textures.py --pixels; with drawing) or lite (tools/m4/lite.py; without).
The folders after that go next to the game under their own names: pixels, movies (tools/m6/movies.py), fonts. With drawing the first two are needed, and shaders.pak (tools/m6/latte.py; a file).
Only these folders are read, so keys next to the game stay out.
The result is the game's data: only for the owner's own console, never to be shared. The build folder is ignored by git.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import filecmp, shutil, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
game, lite, out = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]) / 'zlau/game'
jobs = [(game / 'exefs' / n, out / 'exefs' / n) for n in ('main', 'main.npdm', 'rtld', 'sdk', 'subsdk0', 'subsdk1')]
for f in (game / 'romfs').rglob('*'):
    if f.is_file():
        r = f.relative_to(game / 'romfs'); jobs.append((lite / r if (lite / r).exists() else f, out / 'romfs' / r))
beside = [Path(a) for a in sys.argv[4:]]
for f in beside: jobs += [(p, out.parent / f.name / p.relative_to(f)) for p in f.rglob('*') if p.is_file() and p.suffix != '.webm'] if f.is_dir() else [(f, out.parent / f.name)]
def one(j):
    a, b = j
    same = b.exists() and b.stat().st_size == a.stat().st_size and (game in a.parents or filecmp.cmp(a, b, False))     # (changed files: another kind may have the same size)
    if not same:
        b.parent.mkdir(parents=True, exist_ok=True); shutil.copyfile(a, b)
    return a.stat().st_size
with ThreadPoolExecutor(8) as ex: n = sum(ex.map(one, jobs))
# The list of the game's files, so that the console doesn't have to ask the card about each of them (runtime/la/romfs.c)
top = game / 'romfs'; rows = sorted((p.relative_to(top).as_posix(), p.is_dir()) for p in top.rglob('*'))
(out / 'romfs.txt').write_bytes(''.join(f"{'-' if d else (out / 'romfs' / r).stat().st_size} {r}\n" for r, d in rows).encode())
if any(f.name == 'pixels' for f in beside):              # which textures each part of a map needs (runtime/la/nvn/ahead_wiiu.h)
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'm6'))
    import parts
    parts.main(str(lite), str(out.parent / 'parts.bin'))
have = {f for d in (out, *(out.parent / f.name for f in beside if f.is_dir())) for f in d.rglob('*') if f.is_file()}; extra = have - {b for _, b in jobs} - {out / 'romfs.txt'}
print(len(jobs), 'files,', round(n / 1e9, 2), 'GB;', len(extra), 'files that do not belong', *list(extra)[:5])
