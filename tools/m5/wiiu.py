"""M5 on the Wii U: compile and link the listed functions and the runtime into one program, and lay out the SD card folder.

    wiiu.py [build/m5]        after gen.sh. Result: <build/m5>/sd (copy its contents to the SD card; the game files go there separately)

The game code is about 42 MiB; Aroma gives a homebrew program 64. A call reaches 32 MiB, so the busy code goes in the middle and
the linker adds bridges (--relax) for the few calls that are further.
To test in Cemu, build a second one with ZLAU_CFLAGS=-fno-reorder-blocks in another folder (a copy of gen and saves): Cemu 2.6's
fast mode takes a wrong branch in the normal one (f_88eb3b0: 1,999 of 2,000 times, and never in its slow mode).
The result contains translated game code: never share it. Everything stays in the git-ignored build folder.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import array, os, re, shutil, struct, subprocess, sys, zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
B = Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / 'build/m5').resolve()
OBJ, W, SD = B / 'wiiu', B / 'wiiu-link', B / 'sd'
for d in (OBJ, W / 'content/font', SD / 'wiiu/apps', SD / 'zlau/tests'): d.mkdir(parents=True, exist_ok=True)
DKP = Path(subprocess.run(['cygpath', '-m', '/opt/devkitpro'], capture_output=True, text=True, check=True).stdout.strip())
def tool(n): return str(next(p for p in (DKP / 'devkitPPC/bin' / f'{n}.exe', DKP / 'tools/bin' / f'{n}.exe') if p.exists()))
def run(*cmd, **kw):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, **kw)
    if r.stderr.strip(): print(r.stderr.strip()[:6000], file=sys.stderr)
    if r.returncode: sys.exit(f'failed: {" ".join(str(c) for c in cmd)[:300]}')
    return r.stdout
def rsp(name, objs):
    p = W / f'{name}.rsp'; p.write_text('\n'.join('"' + Path(o).as_posix() + '"' for o in objs)); return f'@{p.as_posix()}'

# ---- the game code
run(sys.executable, ROOT / 'tools/m4/objs.py', 'wiiu1', '../gen', '.', '../../..', cwd=OBJ)
m = OBJ / 'Makefile'; mk = re.sub(r'mkdir -p \S+', lambda k: k[0].replace('\\', '/'), m.read_text())
mk = re.sub(r'(?m)^(\S*_hot_\S*\.o:.*\n(?:\t.*\n)*?\t@\$\(CC\) )', r'\1-ffunction-sections ', mk); assert '-ffunction-sections' in mk; m.write_text(mk, newline='\n')
for f in OBJ.rglob('*_table.o'): f.unlink()                      # (their names come from the compiler's command line)
run('make', '-s', '-j' + os.environ.get('ZLAU_JOBS', '20'), cwd=OBJ)
want = {p.relative_to(B / 'gen').with_suffix('.o') for p in (B / 'gen').rglob('*.c')}
objs = sorted(OBJ / o for o in want)
hot = [o for o in objs if '_hot_' in o.name]
cold = [o for o in objs if o not in hot and o.parent.name == 'main']
rest = [o for o in objs if o not in hot and o.parent.name != 'main']

# ---- the runtime
GCC, ARCH = tool('powerpc-eabi-gcc'), ['-mcpu=750', '-meabi', '-mhard-float']
CFLAGS = ['-DESPRESSO', '-D__WIIU__', '-DZLAU_ONE_PROGRAM', *ARCH, '-mpowerpc-gfxopt', '-Wa,-m750cl', '-ffp-contract=off', '-fdata-sections',
          '-ffunction-sections', '-fno-jump-tables', '-O2', '-g1', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-sign-compare', '-Wno-format',
          f'-I{ROOT}/runtime/la', f'-I{ROOT}/runtime/include', f'-I{B}/gen', f'-I{DKP}/wut/include']
LA, CORE = ROOT / 'runtime/la', ROOT / 'runtime/core'
files = [f for f in [*LA.glob('*.c'), *(LA / 'services').glob('*.c'), *(LA / 'nvn').glob('*.c'), CORE / 'simd_ops.c', CORE / 'cpu_atomics.c']
         if not f.stem.endswith('_pc') and f.name != 'rt_rpl_wiiu.c']
shaders = ROOT / 'build/m6/compute/compute_shaders.c'              # the game's compute shaders as C (tools/m6/compute.py)
if shaders.exists(): files.append(shaders); CFLAGS += [f'-I{LA}/nvn', '-Wno-implicit-fallthrough']
def one(f):
    o = W / (f.stem + '.o'); run(GCC, *CFLAGS, '-c', f, '-o', o); return o
with ThreadPoolExecutor(int(os.environ.get('ZLAU_JOBS', '18'))) as ex: rt = list(ex.map(one, files))

# ---- one program
elf, half = W / 'zlau_m5.elf', len(cold) // 2
# The compiler's start-up code (.init, .fini) is put together from pieces that run into each other. A bridge between them would be
# run as part of it, over and over. So what they call goes right next to them.
ld = (DKP / 'wut/share/wut.ld').read_text(); a, z = '      KEEP (*(SORT_NONE(.init)))\n', '      KEEP (*(SORT_NONE(.fini)))\n'
assert ld.count(a) == 1 and ld.count(z) == 1
ld = ld.replace(z, '').replace(a, a + z + '      *crtbegin*.o(.text .text.*)\n      *crtend*.o(.text .text.*)\n')
# The functions that ran in the samples from the console go side by side, busiest first (order.txt, if there is one), so that more of them fit in the
# processor's caches at once. They stay in the middle of the program, or calls to them would need bridges.
order = (B.parent / 'm5/order.txt').read_text().split() if (B.parent / 'm5/order.txt').exists() else []
a = '      *(.text.unlikely .text.*_unlikely .text.unlikely.*)\n'; assert ld.count(a) == 1
first = ''.join(f'      *main/{o.name}(.text .text.*)\n' for o in cold[:half])
ld = ld.replace(a, first + ''.join(f'      *(.text.{f})\n' for f in order) + a)
(W / 'wut.ld').write_text(ld, newline='\n')
specs = (DKP / 'wut/share/wut.specs').read_text(); s = '%:getenv(DEVKITPRO /wut/share/wut.ld)'; assert s in specs
(W / 'wut.specs').write_text(specs.replace(s, (W / 'wut.ld').as_posix()), newline='\n')
run(GCC, f'-specs={W.as_posix()}/wut.specs', *ARCH, '-Wl,--gc-sections', '-Wl,--relax',
    *(f'-Wl,--wrap={f}' for f in ('__syscall_malloc_lock', '__syscall_malloc_unlock', '__ieee754_sqrtf', 'FSAReadFile', 'FSAOpenFileEx', 'FSACloseFile', 'FSASetPosFile', 'FSAGetStatFile', 'FSAFlushFile', 'FSAWriteFile',
      'FSAGetStat', 'FSAMakeDir', 'FSARemove', 'FSARename', 'FSAChangeMode', 'FSATruncateFile', 'FSAOpenDir', 'FSAReadDir', 'FSARewindDir', 'FSACloseDir')), f'-Wl,-Map={W}/zlau_m5.map', '-o', elf,
    rsp('all', [*cold[:half], *hot, *rt, *rest, *cold[half:]]), f'-L{DKP}/wut/lib', '-lwut', '-lm')
print(run(tool('powerpc-eabi-size'), elf))
# While it loads a program, the console also needs room for the list of addresses to correct (87 MiB together with 58 of code: error
# 160-2200; 60 together: starts). Most of that list does nothing: empty entries, and jumps inside .text, which moves as one piece.
def slim(path):
    d = bytearray(path.read_bytes()); big = lambda b: (a := array.array('I', bytes(b)), a.byteswap())[0]
    sh, n = struct.unpack_from('>I', d, 32)[0], struct.unpack_from('>H', d, 48)[0]
    S = [struct.unpack_from('>10I', d, sh + i * 40) for i in range(n)]
    text = next(i for i, s in enumerate(S) if s[1] == 1 and s[3] == 0x02000000); base = S[text][3]
    code, sym = big(d[S[text][4]:S[text][4] + S[text][5]]), next(big(d[s[4]:s[4] + s[5]]) for s in S if s[1] == 2)
    for i, s in enumerate(S):
        if s[1] != 4: continue
        a, keep = big(d[s[4]:s[4] + s[5]]), array.array('I')
        for k in range(0, len(a), 3):
            at, kind, y = a[k], a[k + 1] & 255, a[k + 1] >> 8
            if kind == 0: continue
            if kind == 10 and s[7] == text and sym[y * 4 + 3] & 0xffff == text:
                w = code[(at - base) // 4] & 0x3fffffc; w -= (w & 0x2000000) << 1
                if (at + w - sym[y * 4 + 1] - a[k + 2]) & 0xffffffff: sys.exit(f'the jump at {at:#x} does not go where its entry says')
                continue
            keep.extend(a[k:k + 3])
        print(f'section {i}: {len(a) // 3} address corrections, {len(keep) // 3} needed') if len(a) > 30000 else None
        keep.byteswap(); d[s[4]:s[4] + len(keep) * 4] = keep.tobytes(); struct.pack_into('>I', d, sh + i * 40 + 20, len(keep) * 4)
    out = path.with_name('slim.elf'); out.write_bytes(d); return out
def load_size(path):                                             # code + what is loaded with it + the room to do it, from the file's own header
    d = path.read_bytes(); sh, n = struct.unpack_from('>I', d, 32)[0], struct.unpack_from('>H', d, 48)[0]
    s = next(s for i in range(n) if (s := struct.unpack_from('>10I', d, sh + i * 40))[1] == 0x80000004)
    raw = d[s[4]:s[4] + s[5]]
    f = struct.unpack_from('>13I', zlib.decompress(raw[4:]) if s[2] & 0x08000000 else raw)
    return (f[1] + f[5] + f[7]) / 2**20
rpx = W / 'zlau_m5.rpx'
init = run(tool('powerpc-eabi-objdump'), '-d', '--start-address=0x02000000', '--stop-address=0x02000200', elf)
init = re.search(r'<__init>:(.*?)blr.*?<__fini>:(.*?)blr', init, re.S)
if not init or 'bctr' in init[0]: sys.exit('the start-up code has a bridge in it')
run(tool('elf2rpl'), slim(elf), rpx)
print(f'{load_size(rpx):.1f} MiB to load')
if load_size(rpx) > 62: sys.exit('too big: Aroma gives a homebrew program 64 MiB')
shutil.copyfile(ROOT / 'build/m4/DejaVuSans.ttf', W / 'content/font/DejaVuSans.ttf')
shutil.copytree(ROOT / 'res/fonts', W / 'content/fonts', dirs_exist_ok=True)      # free ones, with their licence
(W / 'content/shaders.pak').unlink(missing_ok=True)
for a, b in (('ours/color.gsh', 'show_color.gsh'), ('ours/depth.gsh', 'show_depth.gsh'), ('ours/movie.gsh', 'show_movie.gsh')):      # M6 (the game's own shaders are on the SD card: shaders.pak)
    if (ROOT / 'build/m6' / a).exists(): shutil.copyfile(ROOT / 'build/m6' / a, W / 'content' / b)
out = SD / 'wiiu/apps/zlau_m5.wuhb'
run(tool('wuhbtool'), rpx, out, f'--content={W}/content', '--name=ZLAU M5 speed test', '--short-name=ZLAU M5', '--author=ZLAU')

# ---- the SD card: one folder per test, with its save and how Link moves
LOAD = '300:A,400:A,700:L+R,900:L+R,1100:L+R,1300:A,1500:A,1700:A'
WALK, SHORT = (LOAD + ',2100:SUP*300,2400:SDOWN*300', '2100,600'), (LOAD + ',2100:SLEFT*20,2160:SRIGHT*20', '2100,120')
for area, (keys, loop) in {'village': WALK, 'overworld': WALK, 'dungeon': SHORT, 'house': SHORT}.items():
    d = SD / 'zlau/tests' / area; shutil.rmtree(d, ignore_errors=True); shutil.copytree(B / 'saves' / area, d / 'save')
    (d / 'settings.txt').write_text(f'LAA_INPUT_SCRIPT={keys}\nLAA_INPUT_LOOP={loop}\n', newline='\n')
(SD / 'zlau/settings.txt').write_text('ZLAU_TIMING=1\nZLAU_FRAMES=3900\nZLAU_SECONDS=1200\nZLAU_TRACE_FILES=1\n', newline='\n')
print(out, out.stat().st_size >> 20, 'MiB')
(SD / 'zlau/next.txt').write_text('0\n', newline='\n')               # (starts again with the first area)
