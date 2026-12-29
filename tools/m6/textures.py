"""M6: the game's textures, shader files and effects for the Wii U: smaller, and no texture in a format its graphics chip can't read.

    textures.py <romfs folder> <output folder> [--big 512] [--cube 128] [--jobs 12]          (Linux: it builds textures.c with gcc)

Textures of at least --big pixels lose their biggest size (their half size is already in the file, so nothing is compressed again);
light maps (cubes) of at least --cube too. ASTC and BC7 become BC1, or BC3 if they are see-through somewhere; the big ones without
smaller sizes are halved, and so are the pictures of dungeon panels (twice: the shading of the world map). Shader files and the shaders of effects: see shader_files.py. Only files that change are written. They are made from game files: they stay in the git-ignored build folder.
With --pixels <folder>, the pixels of a texture (from 4 KiB up) go to a file of their own there, one for each file of the game, and 512 bytes that
say where they are take their place: runtime/la/nvn/textures_wiiu.c reads them when the texture is drawn. The game never looks at pixels.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
"""
import argparse, collections, ctypes, os, struct, subprocess, sys, tempfile, zlib
from concurrent.futures import ProcessPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'm4'))
import lite, shader_files
from lite import p32, p64, u32, u64, up

NVN = {0x201: 0x01, 0x901: 0x0D, 0xB01: 0x25, 0xB06: 0x38, 0x1A01: 0x42, 0x1A06: 0x46, 0x1C01: 0x44, 0x1C06: 0x48, 0x1D01: 0x49, 0x1D02: 0x4A,
       0x1E01: 0x4B, 0x1E02: 0x4C, 0x2001: 0x4F, 0x2006: 0x50}                    # the file's formats -> the graphics library's
NVN.update({(0x2D + k) << 8 | 6: 0x87 + k for k in range(14)})
NVN.update({(0x2D + k) << 8 | 1: 0x79 + k for k in range(14)})
BACK = {v: k for k, v in NVN.items()}
lib = args = None
apart = None                                         # the file for pixels: [number, open file or None]


def stand_in(pixels):
    """512 bytes in place of a texture's pixels. textures_wiiu.c knows this layout"""
    number, f = apart
    if f is None:
        os.makedirs(args.pixels, exist_ok=True)
        f = apart[1] = open(os.path.join(args.pixels, f'{number:04d}.pix'), 'wb')
    at = f.tell()
    f.write(pixels + bytes(-len(pixels) % 512))
    b = struct.pack('<8sIIII', b'ZLAUPIX1', number, at, len(pixels), zlib.crc32(pixels))
    return b + bytes(512 - len(b))


def bntx(b):
    b = bytes(b)
    size, rlt, brtd = u32(b, 0x1C), u32(b, 0x18), u64(b, 0x30)
    assert b[:4] == b'BNTX' and b[brtd:brtd + 4] == b'BRTD' and b[rlt:rlt + 4] == b'_RLT' and brtd < rlt < size
    out, any_change = bytearray(b[:brtd + 0x10]), False
    texts = [u64(b, u64(b, 0x28) + 8 * i) for i in range(u32(b, 0x24))]
    for t in sorted(texts, key=lambda t: u64(b, u64(b, t + 0x70))):
        assert b[t:t + 4] == b'BRTI'
        levels, fmt = struct.unpack_from('<H', b, t + 0x16)[0], u32(b, t + 0x1C)
        w, h, depth, layers, tall = (u32(b, t + o) for o in (0x24, 0x28, 0x2C, 0x30, 0x34))
        table, n = u64(b, t + 0x70), u32(b, t + 0x50)
        first = u64(b, table)
        pixels, offsets, r = b[first:first + n], None, -1
        if fmt in NVN and depth == 1 and layers in (1, 6):
            most, hard = max(w, h), fmt >> 8 >= 0x2D or fmt >> 8 == 0x20
            drop = int(most >= (args.cube if layers == 6 else args.big) and (levels > 2 or (levels == 1 and hard and most >= 2 * args.big)))
            name = u64(b, t + 0x60)
            name = b[name + 2:name + 2 + struct.unpack_from('<H', b, name)[0]]
            if levels == 1 and hard and most >= 320 and name.startswith((b'PanelLv', b'FldChipUnderlay')): drop += 1    # shown small; soft shadows
            info = (ctypes.c_uint32 * 6)(NVN[fmt], w, h, layers, levels, tall)
            room = up(w, 16) * up(h, 16) * 4 * layers + 0x20000
            to, offsets = ctypes.create_string_buffer(room), (ctypes.c_uint64 * 16)()
            r = lib.convert(pixels, info, drop, to, room, offsets)
            assert r, 'a texture that cannot be done'
        at = up(len(out), 0x1000 if len(out) == brtd + 0x10 else 0x200)
        out += bytes(at - len(out))
        if r > 0:
            any_change = True
            pixels = to.raw[:r]
            p32(out, t + 0x1C, BACK[info[0]]); p32(out, t + 0x24, info[1]); p32(out, t + 0x28, info[2]); p32(out, t + 0x34, info[5]); p32(out, t + 0x50, r)
            struct.pack_into('<H', out, t + 0x16, info[4])
        for m in range(levels):
            p64(out, table + 8 * m, at + (offsets[min(m, info[4] - 1)] if r > 0 else u64(b, table + 8 * m) - first))
        if apart and len(pixels) >= 4096:
            pixels, any_change = stand_in(pixels), True
        out += pixels
    if not any_change:
        return b
    at = up(len(out), 0x1000 if rlt % 0x1000 == 0 else 0x200)
    out += bytes(at - len(out))
    p64(out, brtd + 8, at - brtd - 0x10 + (u64(b, brtd + 8) - (rlt - brtd - 0x10)))          # the pixel block's size, counted as it was
    p32(out, brtd + 4, at - brtd + (u32(b, brtd + 4) - (rlt - brtd))) if u32(b, brtd + 4) else None
    out += b[rlt:size]
    p32(out, at + 4, at)                             # the table of addresses to fix: its own position, and the pixel part's size
    for s in range(u32(b, rlt + 8)):
        e = at + 16 + 24 * s
        start, n = u32(out, e + 8), u32(out, e + 12)
        if start + n == rlt and start >= brtd:
            p32(out, e + 12, at - start)
    p32(out, 0x18, at)
    p32(out, 0x1C, len(out))
    return bytes(out)


def one(job):
    global lib, args, apart
    src, dst, so, args, number = job
    apart = [number, None] if args.pixels else None
    if lib is None:
        lib = ctypes.CDLL(so)
        lib.convert.restype = ctypes.c_int64
        lib.convert.argtypes = [ctypes.c_char_p, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_char_p, ctypes.c_uint64, ctypes.c_void_p]
        lite.bntx = bntx
    b = open(src, 'rb').read()
    try:
        out = {b'BNTX': bntx, b'FRES': lite.bfres, b'SARC': lite.sarc, b'FSHA': shader_files.bfsha,
               b'VFXB': lambda b: shader_files.ptcl(b, bntx)}.get(b[:4], lambda b: None)(b)
    except Exception as e:
        return src, len(b), 0, repr(e)
    finally:
        if apart and apart[1]: apart[1].close()
    if out is None or out == b:
        return src, 0, 0, None
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    open(dst, 'wb').write(out)
    return src, len(b), len(out), None


if __name__ == '__main__':
    p = argparse.ArgumentParser()
    p.add_argument('src'); p.add_argument('dst')
    p.add_argument('--big', type=int, default=512); p.add_argument('--cube', type=int, default=128)
    p.add_argument('--jobs', type=int, default=12); p.add_argument('--only', default=''); p.add_argument('--pixels', default='')
    a = p.parse_args()
    so, la = os.path.join(tempfile.mkdtemp(), 'textures.so'), os.path.join(HERE, '../../runtime/la')
    subprocess.check_call(['gcc', '-O3', '-shared', '-fPIC', '-Wall', '-I' + la, '-I' + la + '/../include', '-I' + HERE, '-o', so,
                           HERE + '/textures.c', HERE + '/bc.c', la + '/nvn/layout.c', la + '/nvn/astc.c', '-lm'])
    jobs = [(os.path.join(d, f), os.path.join(a.dst, os.path.relpath(d, a.src), f), so, a) for d, _, fs in os.walk(a.src)
            for f in fs if f.endswith(('.bntx', '.bfres', '.arc', '.bfsha', '.ptcl'))]
    jobs = [(*j, k) for k, j in enumerate(sorted(jobs, key=lambda j: j[0])) if a.only in os.path.basename(j[0])]      # (its number stays the same with --only)
    jobs.sort(key=lambda j: -os.path.getsize(j[0]))
    with ProcessPoolExecutor(a.jobs) as ex:
        r = list(ex.map(one, jobs))
    for x in r:
        if x[3]: print('FAILED', os.path.basename(x[0]), x[3])
    print(sum(1 for x in r if x[2]), 'files changed:', sum(x[1] for x in r if x[2]) >> 20, 'MiB ->', sum(x[2] for x in r) >> 20, 'MiB')
