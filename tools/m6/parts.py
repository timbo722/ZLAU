"""M6: which textures each part of a map needs, so that they can be read before the part is seen.

    parts.py <folder with the stand-ins, as made by textures.py --pixels> <output file>

A map's textures are all in one file (map/Field.bntx); the parts (map/Field_08A.bfres) name the ones they use. The game sets all of them up at the
start and never says which come next, but it opens a part long before it is drawn. The output, big-endian:
    "ZLAUPRT1", number of parts, number of entries; for each part: name (24 bytes), first entry, number of entries; for each entry: number of the
    file with the pixels, where in it, how many bytes. A name that begins with '=' stands for a file whose textures are all loaded as soon as the game has
set them up; its one entry has the file's number, 0 and how many there are.
Made from the player's own copy of the game: never to be published.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.
"""
import glob, os, re, struct, sys

ALWAYS = ['effect/Player.ptcl']                          # Link's own effects: needed everywhere, and two of them are big


def textures(path):
    """name -> (number of the file with the pixels, where, size), for the textures whose pixels are apart"""
    b, found = open(path, 'rb').read(), {}
    i = b.find(b'BRTI')
    while i >= 0:
        name_at, = struct.unpack_from('<Q', b, i + 0x60)
        n, = struct.unpack_from('<H', b, name_at)
        levels, = struct.unpack_from('<Q', b, i + 0x70)
        pixels, = struct.unpack_from('<Q', b, levels)
        if b[pixels:pixels + 8] == b'ZLAUPIX1':
            found[b[name_at + 2:name_at + 2 + n]] = struct.unpack_from('<III', b, pixels + 8)
        i = b.find(b'BRTI', i + 4)
    return found


def main(folder, out):
    parts, entries = [], []
    for bntx in sorted(glob.glob(os.path.join(folder, 'region_common', 'map', '*.bntx'))):
        level, have = os.path.basename(bntx)[:-5], textures(bntx)
        for path in sorted(glob.glob(glob.escape(bntx[:-5]) + '_*.bfres')):
            part = open(path, 'rb').read()
            words = set(re.findall(rb'[\x21-\x7e]{3,}(?=\0)', part))
            # (a name follows its length in two bytes; the second is 0, the first may look like a letter)
            use = sorted({have[w] for w in words if w in have} | {have[w[1:]] for w in words if w[1:] in have})
            i = part.find(b'ZLAUPIX1')                  # its own ones (the light of its surroundings), after the others
            while i >= 0:
                use.append(struct.unpack_from('<III', part, i + 8))
                i = part.find(b'ZLAUPIX1', i + 512)
            name = os.path.basename(path)[:-6].encode()
            assert len(name) < 24, name
            parts.append((name, len(entries), len(use)))
            entries += use
        mine = [p for p in parts if p[0].startswith(level.encode() + b'_')]
        print(f'{level}: {len(have)} textures, {len(mine)} parts')
    for name in ALWAYS:                                  # one entry for the whole file: its number
        b = open(os.path.join(folder, 'region_common', name), 'rb').read()
        i = b.find(b'ZLAUPIX1')
        parts.append((b'=' + os.path.basename(name).encode(), len(entries), 1))
        entries.append((struct.unpack_from('<I', b, i + 8)[0], 0, b.count(b'ZLAUPIX1')))
    with open(out, 'wb') as f:
        f.write(struct.pack('>8sII', b'ZLAUPRT1', len(parts), len(entries)))
        for p in parts: f.write(struct.pack('>24sII', *p))
        for e in entries: f.write(struct.pack('>III', *e))
    print(len(parts), 'parts,', len(entries), 'entries,', os.path.getsize(out) >> 10, 'KiB')


if __name__ == '__main__':
    main(*sys.argv[1:])
