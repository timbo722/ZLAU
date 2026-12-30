"""The letters of the loading screen, as pictures: writes runtime/la/nvn/letters.inc. The font is Aileron Regular (Sora Sagano, CC0 1.0), which comes with
Pillow. The game's own fonts can't be used there: they belong to the player's copy, and are read later.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
f = ImageFont.load_default(26); assert f.getname() == ('Aileron', 'Regular')
HIGH, widths, starts, data = 34, [], [], []
for c in map(chr, range(32, 127)):
    w = round(f.getlength(c)) + 2                               # (a pixel of room on each side; it is taken off again when written)
    p = Image.new('L', (w, HIGH)); ImageDraw.Draw(p).text((1, 0), c, 255, f)
    b = [(v + 8) // 17 for v in p.tobytes()]
    if len(b) & 1: b.append(0)
    widths.append(w); starts.append(len(data)); data += [b[i] << 4 | b[i + 1] for i in range(0, len(b), 2)]
def rows(v, n=40): return ',\n'.join('    ' + ', '.join(map(str, v[i:i + n])) for i in range(0, len(v), n))
Path(__file__).resolve().parents[2].joinpath('runtime/la/nvn/letters.inc').write_text(
    '// Made by tools/m6/letters.py: the letters from space to ~, 16 shades, two pixels in a byte. Font: Aileron Regular (Sora Sagano, CC0 1.0).\n'
    '// Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE.\n'
    f'#define LETTER_HIGH {HIGH}\nstatic const uint8_t letter_wide[95] = {{\n{rows(widths)} }};\nstatic const uint16_t letter_at[95] = {{\n{rows(starts, 24)} }};\n'
    f'static const uint8_t letter_data[{len(data)}] = {{\n{rows(data)} }};\n', newline='\n')
print(len(data), 'bytes')
