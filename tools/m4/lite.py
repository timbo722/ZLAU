"""M4: copies of the game's texture files with the pixels left out, for running without graphics.

    lite.py <romfs folder> <output folder>

Only files that change are written. The copies are made from game files: they stay in the git-ignored build folder.
Every description of a texture (size, format, name, where its pixels would be) stays as it is; the pixel block at the
end of each BNTX file is dropped, and what followed it moves up. Handles .bntx, BNTX inside .bfres and inside .arc.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
"""
import os, struct, sys
from concurrent.futures import ProcessPoolExecutor

u32 = lambda b, o: struct.unpack_from('<I', b, o)[0]
u64 = lambda b, o: struct.unpack_from('<Q', b, o)[0]
p32 = lambda b, o, v: struct.pack_into('<I', b, o, v)
p64 = lambda b, o, v: struct.pack_into('<Q', b, o, v)
up = lambda n, a: (n + a - 1) & -a


def bntx(b):
    """header and descriptions | BRTD block header (pixels dropped) | table of addresses to fix"""
    assert b[:4] == b'BNTX'
    size, rlt, brtd = u32(b, 0x1C), u32(b, 0x18), u64(b, 0x30)
    assert b[brtd:brtd + 4] == b'BRTD' and b[rlt:rlt + 4] == b'_RLT' and brtd < rlt < size
    out = bytearray(b[:brtd + 0x10])
    out += bytes(up(len(out), 0x100) - len(out))
    at = len(out)
    out += b[rlt:size]
    p32(out, at + 4, at)                             # the table's own position
    p32(out, 0x18, at)
    p32(out, 0x1C, len(out))
    return bytes(out)


def bfres(b):
    """the embedded files are the last part before the address table"""
    b = bytearray(b)
    rlt = u32(b, 0x18)
    assert b[rlt:rlt + 4] == b'_RLT' and u32(b, rlt + 8) == 5
    sec = rlt + 16 + 24 * 4
    _, start, size, first, count = struct.unpack_from('<QIIII', b, sec)
    if not count:
        return None
    entries = rlt + 16 + 24 * 5
    slots = []
    for k in range(first, first + count):
        pos, structs, offsets, pad = struct.unpack_from('<IHBB', b, entries + 8 * k)
        for s in range(structs):
            for _ in range(offsets):
                slots.append(pos)
                pos += 8
            pos += 8 * pad
    files = sorted((u64(b, s), s) for s in slots)
    if not any(b[o:o + 4] == b'BNTX' for o, _ in files):
        return None
    assert files[0][0] == start
    out = b[:start]
    for o, s in files:
        n = u64(b, s + 8)
        data = b[o:o + n]
        if data[:4] == b'BNTX':
            data = bntx(data)
        out += bytes(up(len(out), 0x1000) - len(out))
        p64(out, s, len(out))
        p64(out, s + 8, len(data))
        out += data
    end = len(out)
    out += bytes(up(end, 0x1000) - end)
    at = len(out)
    table = bytearray(b[rlt:])
    p32(table, 4, at)
    p32(table, 16 + 24 * 4 + 12, end - start)
    out += table
    p32(out, 0x18, at)
    p32(out, 0x1C, len(out))
    return bytes(out)


def sarc(b):
    b = bytearray(b)
    assert b[:4] == b'SARC' and b[0x14:0x18] == b'SFAT'
    data, n = u32(b, 0x0C), struct.unpack_from('<H', b, 0x1A)[0]
    out, changed = b[:data], False
    for k in sorted(range(n), key=lambda k: u32(b, 0x20 + 16 * k + 8)):
        e = 0x20 + 16 * k
        f = bytes(b[data + u32(b, e + 8):data + u32(b, e + 12)])
        if f[:4] == b'BNTX':
            f, changed = bntx(f), True
        out += bytes(up(len(out), 0x1000 if f[:4] in (b'BNTX', b'BNSH') else 0x100) - len(out))
        p32(out, e + 8, len(out) - data)
        out += f
        p32(out, e + 12, len(out) - data)
    p32(out, 8, len(out))
    return bytes(out) if changed else None


def one(job):
    src, dst = job
    b = open(src, 'rb').read()
    out = {b'BNTX': bntx, b'FRES': bfres, b'SARC': sarc}.get(b[:4], lambda b: None)(b)
    if out is None or len(out) >= len(b):
        return 0, 0
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    open(dst, 'wb').write(out)
    return len(b), len(out)


if __name__ == '__main__':
    src, dst = sys.argv[1:3]
    jobs = [(os.path.join(d, f), os.path.join(dst, os.path.relpath(d, src), f)) for d, _, fs in os.walk(src)
            for f in fs if f.endswith(('.bntx', '.bfres', '.arc'))]
    with ProcessPoolExecutor(12) as ex:
        r = list(ex.map(one, jobs, chunksize=8))
    print(sum(1 for a, _ in r if a), 'files:', sum(a for a, _ in r) >> 20, 'MiB ->', sum(o for _, o in r) >> 20, 'MiB')
