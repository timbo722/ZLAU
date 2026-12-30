# Credits

ZLAU is licensed under GPL-3.0 (see [LICENSE](LICENSE)). Files taken from other projects keep their original
copyright notices, and are listed here with the commit they came from.

## From the toolkit (GPL-3.0, Nikita56792)

- [switch-wiiu-recomp](https://github.com/Nikita56792/switch-wiiu-recomp)

| File here | Source file | Commit | Changes |
|---|---|---|---|
| `recompiler/gen.py` | same path in `switch-wiiu-recomp` | `dff9a76` | Paired-single code only in Wii U builds; one atomic operation works around a known flaw of the Wii U's processor (`dcbst`) |
| `recompiler/simd_c.py`, `nso.py`, `analyze.py` | same | `dff9a76` | Only comments |
| `recompiler/lifter.py` | same | `dff9a76` | Only comments and the wording of one message |
| `runtime/core/simd_ops.c` | same | `dff9a76` | Two of another game's addresses removed; uses ZLAU's smaller thread header; shorter ways for common vector operations |
| `runtime/core/cpu_atomics.c` | same | `dff9a76` | `dcbst` before each conditional store, for the same flaw; 64-bit operations use a floating-point load and a small lock instead of the console's mutexes |
| `runtime/include/rt.h` | same | `dff9a76` | Address map for Link's Awakening; only what translated code and `runtime/core` need is kept |
| `runtime/include/kernel.h` | same | `dff9a76` | Only the cache of indirect calls is kept |
| `runtime/include/guest_mem.h`, `rpl_shared.h`, `simd.h`, `simd_hot.h` | same | `dff9a76` | Names that began with another game's now begin with ZLAU's; comments |
| `runtime/include/cpu.h` | same | `dff9a76` | The same, and two new functions are declared |

Written new for ZLAU, but following the toolkit author's design:

- `runtime/la/dispatch.c`: how the cache of indirect calls is filled (`runtime/core/dispatch.c`)
- `runtime/la/rt_rpl.h`, `rt_rpl_wiiu.c`, `main_wiiu.c`: a helper library with a table of functions, and the loading of code libraries
  (`runtime/core/rt_rpl_stub.c`, `main_wiiu.c`)
- `tools/m5/wiiu.py`: the way the code is split and linked, compiler flags, and title file fields (`recompiler/rpl_pack.py`,
  `tools/packaging/`)
- `tools/m5/wiiu.py`: leaving out empty relocations (`tools/recomp/strip_rpl_none_relocs.py`); no code taken

All of these files were changed in December 2026. The toolkit's own files carry no copyright lines. Its licence is GPL-3.0 (the text is in
[LICENSE](LICENSE)), author Nikita56792.

## From ZLAA (MIT, Copyright (c) 2026 timbo722)

- ZLAA: game knowledge (30 fps behaviour, services, recorded function lists)

| File here | Source file | Commit | Changes |
|---|---|---|---|
| `runtime/la/`: `guest_memory.h`, `hle.c/.h`, `input.c/.h`, `ipc.c/.h`, `kernel.c/.h`, `kthread.c`, `memory_pc.c` (from `guest_memory.c`), `nso_loader.c/.h`, `romfs.c/.h`, `svc.c` | `runtime/`, same names | `e722384` | 32-bit addresses, big-endian machines, `os.h` in place of pthreads; each file says more |
| `runtime/la/movie.c/.h` | `runtime/movie/` | `e722384` | No VP9 decoder: the pictures come from `movie_wiiu.c`, the times and the sound from the game's own file |
| `runtime/la/services/` (all) | `runtime/services/` | `e722384` | Byte order; in `audio.c` samples are decoded and resampled in blocks, and the result goes to `sound.h` |
| `runtime/la/nvn/`: `device.c`, `layout.c`, `memory.c`, `nvn.c/.h`, `state.c`, `texture.c`, `cmdbuf.c` | `runtime/nvn/` | `e722384` | `cmdbuf.c` is rewritten |
| `res/fonts/` (all) | `res/fonts/` | `e722384` | None. These are Noto Sans CJK fonts (SIL Open Font License 1.1, see `res/fonts/OFL-NotoSansCJK.txt`) |
| `runtime/la/nvn/counter_wiiu.c` (part), `runtime/la/nvn/osd_font.h` | `runtime/render/render.c` (the overlays), `runtime/render/osd_font.h` | `e722384` | The look, painting and counting of the frame counter, for the Wii U's graphics; only two sizes of the letters. The letters are Nunito ExtraBold (SIL Open Font License 1.1, see `licenses/OFL-Nunito.txt`) |
| `runtime/la/nvn/astc.c/.h`, `tools/m6/bc.c/.h` | `runtime/render/`, same names | `e722384` | Only comments |

`runtime/la/recomp_runtime.h` is new, but keeps the names that ZLAA's file of the same name gives to things.

Which state means what, and the order of things while drawing, was learned from ZLAA's renderer (`draw_wiiu.c` and others say so at the top).

The full licence text is in [licenses/ZLAA-LICENSE](licenses/ZLAA-LICENSE). None of the files taken contain code marked as coming from LAS Recomp or Ryujinx.

ZLAA's list of functions that ran in recorded play is read from its own folder and not copied here.

Some parts of ZLAA come from [LAS Recomp](https://github.com/peiikai/LASRecomp) (MIT, Copyright (c) 2026 Peiikai) and
Ryujinx (MIT, Copyright (c) Ryujinx Team and Contributors). If any of those parts are used here, their full notices
must be included too.

Code only moves from ZLAA to ZLAU. GPL code from here must never be copied into ZLAA.

## New in ZLAU

Everything not listed above is new. The main parts:

- `CREDITS.md`, `.gitignore`, `.gitattributes`, `requirements.txt`
- Faster code from the recompiler: `recompiler/lanes.py`, `returns.py`, `shuffles.py`, `runtime/include/lanes.h`; tests `tests/test_shuffles.py`, `test_strict.py`
- Commit check: `.githooks/`, `tools/check_commit.py`, `tests/test_check_commit.py`
- Wii U hello-world: `tests/hello/`
- The tools in `tools/m6/`. They run the toolkit's shader converter (`shaders/`), its author's
  `translate.c` (GPL-3.0, like the toolkit), and the shader compiler [CafeGLSL](https://github.com/Exzap/CafeGLSL) 1.0.0-rc1 (MIT, based on Mesa; Windows and Linux builds). Reading the game's files needs [lz4](https://github.com/python-lz4/python-lz4)
  (BSD-3-Clause) and [zstandard](https://github.com/indygreg/python-zstandard) (BSD-3-Clause). None of these are included here
- Saving each step of a picture (`ZLAU_TARGETS`) is an idea from ZLAA (`LAA_DUMP_DRAWS_AT`); the code is new
- M6, late groups in shaders: `tools/m6/late.py`, test `tests/test_late.py`. Written here; the way it mends them comes from the toolkit's `shaders/r600_audit.py`, which does it for a related case.
- M6, movies: `tools/m6/movies.py` (makes the pictures of the player's own movies readable for the Wii U, with [ffmpeg](https://ffmpeg.org) and x264, GPL, by way of
  [imageio-ffmpeg](https://github.com/imageio/imageio-ffmpeg), BSD-2-Clause; none of these are included here), `runtime/la/movie_wiiu.c/.h`
- The interpreter for functions that are not in the program: `runtime/la/interpret.c/.h`, `tools/m5/interpret.py`
- Functions of the game replaced by hand: `runtime/la/hand.c/.h` (speed), `steps.c/.h` (the end of a physics step), `letters.c/.h` (new letters), `frees_wiiu.c` (memory given back twice)
- Sound on the Wii U: `runtime/la/sound.h`, `sound_wiiu.c`
- Saving without making the game wait: `runtime/la/services/saves.c/.h`, tests `tests/saves.sh`, `tests/test_saves.c`
- For finding faults: `runtime/la/heard.c/.h` (sounds), `pace.c/.h` (the game's speed), `nvn/dark_wiiu.c` (flicker), `carry_wiiu.c`, `keeps_wiiu.c`, `runtime/include/keeps.h` (registers),
  `names_wiiu.c`, `net_wiiu.c` (the log over the home network), `reads_wiiu.c`, `waits_wiiu.c` (freezes)
- M6, drawing: `runtime/la/nvn/`: `draw_wiiu.c`, `gpu_wiiu.c/.h`, `shaders_wiiu.c`, `textures_wiiu.c`, `ahead_wiiu.h`, `commands.h`, `tiles.c/.h`, `draw_pc.c`, `lamps.h`; tests `tests/shaders.sh` with `test_halves.py`, `test_lean.py`, `test_lamps.py`, `test_cubes.py` and `test_compute.py`
  (they use [GLM](https://github.com/g-truc/glm) 1.0.1, MIT, not included here)
- Loading screen: `runtime/la/loading.c/.h`, `tools/m6/letters.py`, `runtime/la/nvn/letters.inc` (made from the font Aileron Regular by Sora Sagano, CC0 1.0, as it comes with [Pillow](https://github.com/python-pillow/Pillow), MIT-CMU, not included here)
- M5: `runtime/la/timing.c/.h` (timing updates and draws apart; the two limits that stop the game skipping refreshes were found by ZLAA),
  `links.c/.h`, `check_wiiu.c`, `sqrt_wiiu.c`, `samples_wiiu.c`, `tests/sqrt.c`, `watch_wiiu.c`, and the tools in `tools/m5/`
- M4: `runtime/la/arena.c` (placing the game's memory), `boot.c`, `leaf.c`, `os.h`, `os_pc.c`, `os_wiiu.c`, `pad_wiiu.c` (the GamePad), `posix.h`, `memory_wiiu.c`, `main_pc.c`, `nvn/present.c`,
  and the tools in `tools/m4/`

## Used to build and run it (not included here)

- [devkitPro](https://devkitpro.org)'s devkitPPC, with the compiler [GCC](https://gcc.gnu.org) (GPL-3.0-or-later, with the GCC Runtime Library Exception)
- [wut](https://github.com/devkitPro/wut) (zlib License), the library for Wii U programs, and [wut-tools](https://github.com/devkitPro/wut-tools) (GPL-2.0)
- [Capstone](https://www.capstone-engine.org) (BSD-3-Clause) and [Unicorn](https://www.unicorn-engine.org) (GPL-2.0) in the recompiler; Unicorn also in the tests
- [Aroma](https://aroma.foryour.cafe) on the Wii U, and [Cemu](https://cemu.info) (MPL-2.0) for tests on a PC

## Legal

An unofficial fan project, not affiliated with or endorsed by Nintendo. No game files, keys, or code or assets made
from the game are included.
