"""M6: the game's shader files without the Switch's programs. The Wii U has its own (shaders.pak), found by a number made from the
Switch program. So a program is replaced by its first 64 bytes, that number, and its constants; the tables that only describe the
programs (names of what they read) are left out, and equal control parts are kept once.

Used by textures.py, for the shader files (.bfsha) and the effects (.ptcl).
Everything in these files is found through pointers, and each file has a table of where its pointers are: that is what this goes by.
A program's stub: 0 its first 64 bytes; 0x40 "ZLAU"; 0x48 the number (runtime/la/nvn/state.c, shader_hash); 0x100 the constants.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
"""
import bisect, struct

u32 = lambda b, o: struct.unpack_from('<I', b, o)[0]
u64 = lambda b, o: struct.unpack_from('<Q', b, o)[0]
p32 = lambda b, o, v: struct.pack_into('<I', b, o, v)
p64 = lambda b, o, v: struct.pack_into('<Q', b, o, v)
up = lambda n, a: (n + a - 1) & -a


def table(b, base=0):
    """the pointer table: [(start, size, [positions of the pointers into it])]"""
    r = base + u32(b, base + 0x18)
    assert b[r:r + 4] == b'_RLT'
    n, out = u32(b, r + 8), []
    for k in range(n):
        start, size, first, count = struct.unpack_from('<IIII', b, r + 16 + 24 * k + 8)
        slots = []
        for e in range(first, first + count):
            pos, structs, offsets, pad = struct.unpack_from('<IHBB', b, r + 16 + 24 * n + 8 * e)
            for _ in range(structs):
                slots += range(pos, pos + 8 * offsets, 8)
                pos += 8 * (offsets + pad)
        out.append((start, size, slots))
    return out


def make_table(at, sections):
    head, body, first = struct.pack('<4sIII', b'_RLT', at, len(sections), 0), b'', 0
    for start, size, slots in sections:
        entries, slots, i = [], sorted(slots), 0
        while i < len(slots):                        # pointers in a row are one entry; the same distance apart too
            n = 1
            while i + n < len(slots) and n < 255 and slots[i + n] == slots[i] + 8 * n: n += 1
            step, s = 0, 1
            if i + n < len(slots):
                step = slots[i + n] - slots[i]
                if step % 8 == 0 and 0 <= step // 8 - n < 256:
                    while s < 65535 and i + n * (s + 1) <= len(slots) and all(slots[i + n * s + k] == slots[i] + step * s + 8 * k for k in range(n)): s += 1
            entries.append(struct.pack('<IHBB', slots[i], s, n, step // 8 - n if s > 1 else 0))
            i += n * s
        head += struct.pack('<QIIII', 0, start, size, first, len(entries))
        body += b''.join(entries)
        first += len(entries)
    return head + body


def fnv(data):
    h = 0xcbf29ce484222325
    for x in data: h = (h ^ x) * 0x100000001B3 & 0xFFFFFFFFFFFFFFFF
    return h


def bnsh(b, describe=False):
    """one library of programs -> (the new one, a function: old address in it -> new address). describe: keep the descriptions"""
    b = bytearray(b)
    assert b[:4] == b'BNSH' and b[0x60:0x64] == b'grsc'
    sec = table(b)
    assert len(sec) == 6
    slots = {s: k for k, (_, _, l) in enumerate(sec) for s in l}
    starts = {u64(b, s) for s in sec[0][2]}          # where the pieces of the first part begin
    count, variations = u32(b, 0x7C), u64(b, 0x80)
    head = sec[1][0]                                 # everything before the space for the graphics library's objects
    stubs, codes, controls, described = bytearray(), {}, {}, []
    sizes = {}
    moved = {}                                       # pointers that now go to the stubs: position -> offset there
    same_control = {}
    for v in range(count):
        for which in range(3):
            prog = u64(b, variations + 64 * v + 8 * which)
            if not prog: continue
            if prog + 0x78 in slots and not describe and not u64(b, prog + 8 * 6): described.append(prog + 0x78)     # (stage 6, compute: the game
                                                     # divides by its group size, which is in the description. Without it, it asks for 0 groups)
            for stage in range(1, 7):
                s = u64(b, prog + 8 * stage)
                if not s: continue
                control, code = u64(b, s + 8), u64(b, s + 16)
                if not code: continue
                if control not in controls:
                    controls[control] = (u32(b, control + 0x700), u32(b, control + 0x6FC))
                at, n = controls[control]
                key = code, at, n
                if key not in codes:
                    codes[key] = len(stubs)
                    stubs += b[code:code + 0x40] + b'ZLAU' + bytes(4) + struct.pack('<Q', fnv(b[code:code + at + n])) + bytes(0xB0)
                    stubs += b[code + at:code + at + n]
                    stubs += bytes(up(len(stubs), 0x100) - len(stubs))
                moved[s + 16] = codes[key]
                size = min(u32(b, s + 0x1C), 0x850)  # in effects more follows, up to 24 KiB: nothing of ours reads it
                sizes[control] = size, u32(b, s + 0x1C)
                p32(b, s + 0x1C, size)
                p32(b, s + 0x18, up(0x100 + n, 0x100))
                p32(b, control + 0x700, 0x100)
                same = same_control.setdefault(bytes(b[control:control + size]), control)
                p64(b, s + 8, same)
    for s in described: p64(b, s, 0)
    for s in described: del slots[s]

    # what only the descriptions led to goes; with describe only the control parts there are more than one of
    if describe:
        starts = {c + s for c, (_, s) in sizes.items()} | {c + s for c, (s, _) in sizes.items()}
        extra = {c + s for c, (s, whole) in sizes.items() if s < whole}
    marks = sorted({0, 0x60, head} | {t for t in starts if t < head} | set(controls))
    marks = [m for m in marks if not variations < m < variations + 64 * count]      # (this list stays in one piece)
    chunk = lambda a: bisect.bisect_right(marks, a) - 1
    leads = {}
    for s in slots:
        if s < head and u64(b, s) < head: leads.setdefault(chunk(s), []).append(chunk(u64(b, s)))
    seen = {0, chunk(0x60)}                          # the header, and the container after it (nothing points there from the header)
    todo = list(seen)
    while todo:
        for t in leads.get(todo.pop(), ()):
            if t not in seen: seen.add(t); todo.append(t)
    if describe: seen = {i for i, m in enumerate(marks) if m not in extra and (m not in controls or m in same_control.values())}
    out, place = bytearray(), {}
    for i in range(len(marks) - 1):
        if i not in seen: continue
        out += bytes((marks[i] - len(out)) % 16)
        place[i] = len(out)
        out += b[marks[i]:marks[i + 1]]
    where = lambda a: place[chunk(a)] + a - marks[chunk(a)]
    end0 = len(out)
    out += bytes(up(len(out), 0x100) - len(out) + sec[1][0] % 0x100)
    start1 = len(out)
    out += b[sec[1][0]:sec[1][0] + sec[1][1]]
    out += bytes(up(len(out), 0x1000) - len(out))
    start4 = len(out)
    stubs += bytes(up(len(stubs), 0x1000) - len(stubs))
    out += stubs
    start5 = len(out)
    out += b[sec[5][0]:sec[5][0] + sec[5][1]]
    out += bytes(up(len(out), 8) - len(out))
    new = [[] for _ in sec]
    for s, k in slots.items():
        if s >= head:                                # (in the other parts there are none)
            raise ValueError('a pointer outside of the first part')
        if chunk(s) not in seen: continue
        a, to = u64(b, s), where(s)
        if s in moved: a = start4 + moved[s]
        elif k == 0: a = where(a)
        elif k == 1: a = start1 + a - sec[1][0]
        elif k == 4:
            assert a == sec[4][0], 'a pointer to a program from elsewhere'
            a = start4
        elif k == 5: a = start5 + a - sec[5][0]
        else: raise ValueError('a pointer to part %d' % k)
        p64(out, to, a)
        new[k].append(to)
    pool = u64(b, 0x88)
    assert u32(b, pool + 4) == sec[4][1]
    p32(out, where(pool) + 4, len(stubs))
    p32(out, 0x10, start5 + u32(b, 0x10) - sec[5][0])       # its name
    for o in (0x64, 0x68):
        assert u32(b, o) == sec[5][0] - 0x60
        p32(out, o, start5 - 0x60)
    at = len(out)
    out += make_table(at, [(0, end0, new[0]), (start1, sec[1][1], new[1]), (start4, 0, []), (start4, 0, []), (start4, len(stubs), new[4]), (start5, sec[5][1], new[5])])
    p32(out, 0x18, at)
    p32(out, 0x1C, len(out))
    return bytes(out), where


def bfsha(b):
    b = bytearray(b)
    assert b[:4] == b'FSHA'
    sec = table(b)
    assert len(sec) == 2
    start, slots = sec[1][0], sec[1][2]
    libs = sorted({u64(b, s) for s in slots if b[u64(b, s):u64(b, s) + 8] == b'BNSH\0\0\0\0'})
    assert libs[0] == start
    out, maps = b[:start], []
    for f in libs:
        out += bytes(up(len(out), 0x1000) - len(out))
        data, where = bnsh(b[f:f + u32(b, f + 0x1C)])
        maps.append((f, len(out), where))
        out += data
    for s in slots:
        a = u64(b, s)
        f, to, where = maps[bisect.bisect_right(libs, a) - 1]
        p64(out, s, to + where(a - f))
    end = len(out)
    out += bytes(up(end, 0x1000) - end)
    at = len(out)
    out += make_table(at, [sec[0], (start, end - start, slots)])
    p32(out, 0x18, at)
    p32(out, 0x1C, len(out))
    return bytes(out)


def ptcl(b, bntx):
    """an effects file: sections one after the other, some with a whole file inside (textures, models, programs), at a multiple of 0x1000.
    The effects library looks up what a program reads by name when it loads one: here the descriptions stay."""
    b, out, at = bytearray(b), bytearray(b[:0x40]), 0x40
    assert b[:4] == b'VFXB' and u32(b, 0x1C) == len(b)
    none = 0xFFFFFFFF
    while True:
        size, child, step, _, data = struct.unpack_from('<5I', b, at + 4)
        tag, end = bytes(b[at:at + 4]), at + step if step != none else len(b)
        here = len(out)
        if tag not in (b'GRTF', b'G3PR', b'GRSN'):
            out += b[at:end]
        else:
            top = child + 0x20
            if tag != b'GRSN': top += u32(b, at + child + 4)         # a list of names comes first
            assert not any(b[at + top:at + data])
            files = [(at + data, size, here)]
            if tag == b'GRSN':
                c = at + child
                assert b[c:c + 4] == b'GRSC' and u32(b, c + 12) == none
                files.append((c + u32(b, c + 20), u32(b, c + 4), here + child))
            out += b[at:at + top]
            for start, n, owner in files:
                f = bytes(b[start:start + n])
                f = bntx(f) if f[:4] == b'BNTX' else bnsh(f, True)[0] if f[:4] == b'BNSH' else f
                out += bytes(up(len(out), 0x1000) - len(out))
                p32(out, owner + 4, len(f))
                p32(out, owner + 20, len(out) - owner)
                out += f
        if step == none: break
        out += bytes(up(len(out), 16) - len(out))
        p32(out, here + 12, len(out) - here)
        at = end
    p32(out, 0x1C, len(out))
    return bytes(out)
