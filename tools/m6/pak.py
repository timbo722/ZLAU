"""All compiled shader pairs in one file, shaders.pak. A vertex or pixel shader is the same in every pair it is in, so each is in there once.
    header     8 words: "ZSHD", version 4, pairs, size of a pair's entry, parts, where the list of parts is, size of the file, 0
    pairs      in order of their two numbers: PakEntry in gpu_wiiu.h (the converter's entry, where the place and size are the numbers of the two parts here; then the part and the block of lamps of sun.py)
    parts      place and size of each
    a part     read in one go to where the GPU runs it: 16 sizes of uniform blocks, at 0x20 the GX2 structure, at 0x158 its loop constants, at 0x200 the program.
               (The compiler's names and lists are left out: the console's library doesn't use them.)
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import struct
from pathlib import Path
import late
STRUCT, LOOPS, PROGRAM = 0x20, 0x158, 0x200
KINDS = {3: ('vs', 0x134, 0xD0), 6: ('ps', 0xE8, 0xA4)}         # block of a .gsh file: size of its GX2 structure, and where in it the words after the registers start
def halves(gsh):
    """a .gsh file -> its two parts"""
    out, at, head = [], struct.unpack_from('>I', gsh, 4)[0], None
    while at < len(gsh):
        magic, h, _, _, kind, size = struct.unpack_from('>4s5I', gsh, at); assert magic == b'BLK{'
        data = gsh[at + h:at + h + size]; at += h + size
        if kind in KINDS: head = kind, data
        elif kind in (5, 7): assert head[0] == {5: 3, 7: 6}[kind]; out.append(part(*head, data)); head = None
        else: assert kind == 1, f'a block of kind {kind}'
    assert len(out) == 2
    return out
def part(kind, b, program):
    _, size, after = KINDS[kind]; s = bytearray(b[:size]); p = lambda at: struct.unpack_from('>I', b, at)[0]
    length, _, mode, blocks, blocks_at, _, _, first, _, loops, loops_at = struct.unpack_from('>11I', b, after)
    assert length == len(program) and mode == 1 and not first and loops <= 21, 'something in a shader that is not known here'
    used = p(0); program, registers, _ = late.fix(program, used & 0xFF); struct.pack_into('>I', s, 0, used & ~0xFF | registers); struct.pack_into('>I', s, after, len(program))      # (late.py)
    assert not any(b[size - (40 if kind == 3 else 16):size]), 'a ring or stream out'
    limits = [0] * 16
    for i in range(blocks):
        _, n, bytes_ = struct.unpack_from('>3I', b, (blocks_at & 0xFFFFF) + 12 * i)
        if n < 16: limits[n] = (bytes_ + 255) // 256 * 256 if bytes_ < 0xFF00 else 0
    s[after + 4:after + 8] = bytes(4); s[after + 12:] = bytes(len(s) - after - 12); struct.pack_into('>I', s, after + 36, loops)
    out = struct.pack('>16H', *limits) + s; out += bytes(LOOPS - len(out)) + b[loops_at & 0xFFFFF:(loops_at & 0xFFFFF) + 8 * loops]
    return out + bytes(PROGRAM - len(out)) + program
def seventeenth(r):
    """picture number 16 (more.py): its place, and where in the driver's constants its handle would be. 0, 0: there is none"""
    unit = r['ps_refl'].get('more', 255)
    return (0, 0) if unit == 255 else (unit, next(t['handle_offset'] for t in r['ps_meta']['textures'] if t['slot'] == 16))
def write(good, entry, to):
    """good: what compile_one_pair gave; entry: the converter's pack_shader_pak_entry"""
    pairs = {(int(r['vs_hash'], 16), int(r['fs_hash'], 16)): r for r in good}
    number, parts, rows = {}, [], []
    for k in sorted(pairs):
        n = []
        for x in halves(Path(pairs[k]['gsh_path']).read_bytes()):
            if x not in number: number[x] = len(parts); parts.append(x)
            n.append(number[x])
        sun = pairs[k].get('sun'); at = ~0 & 0xFFFFFFFF
        if sun:
            x = halves(Path(sun['gsh_path']).read_bytes())[1]
            if x not in number: number[x] = len(parts); parts.append(x)
            at = number[x]
        rows.append(entry(pairs[k], *n) + struct.pack('>IBBH', at, sun['block'] if sun else 0, *seventeenth(pairs[k])))
    seen = {}
    for k, r in zip(sorted(pairs), rows): assert seen.setdefault(k[0], r[16:20]) == r[16:20], f'vertex program {k[0]:016x} is there in two versions'
    size = len(rows[0]); list_at = 32 + size * len(rows); at = first = (list_at + 8 * len(parts) + 63) & ~63; places = []
    for x in parts: places.append(struct.pack('>2I', at, len(x))); at += len(x) + 63 & ~63
    with open(to, 'wb') as f:
        f.write(struct.pack('>4s7I', b'ZSHD', 4, len(rows), size, len(parts), list_at, at, 0)); f.write(b''.join(rows)); f.write(b''.join(places)); f.write(bytes(first - f.tell()))
        for x in parts: f.write(x + bytes(-len(x) % 64))
    return len(rows), len(parts), at
