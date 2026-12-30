"""Shaders that read more pictures than the converter makes room for. It counts to 16, and two of those places are needed for lists (the lamps, and which lamp reaches which part of
the screen): what doesn't fit is black there. Those are the dark walls in the Animal Village cave. The chip and its compiler have 18 places.
use(M): 15 or 16 pictures and the two lists get a place each. With 17 pictures the lists share the last one: first the lamps, then the rest (storage_texture in draw_wiiu.c puts them there).
The place of picture number 16 comes back as 'more': the converter's own list ends at number 15 (PakEntry in gpu_wiiu.h).
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import inspect, re
import lean
PLACES = 18
def needs(meta): return 15 <= meta.get('tex_count', 0) <= 17
def use(M):
    s = inspect.getsource(whole(M))
    for old, new, n in (('def sanitize_glsl_stage(', 'def sanitize_more(', 1), ('max_regular_tex = max(0, 16 - n_dyn_need)', 'max_regular_tex = max(0, 17)', 1), ('_sim_aux < 16', '_sim_aux < 19', 1),
                        ('next_aux_tex < 16', 'next_aux_tex < 19', 4), ('tex_map = [SHADER_PAK_BIND_NONE] * 16', 'tex_map = [SHADER_PAK_BIND_NONE] * 17', 1), ('if 0 <= entry_slot < 16:', 'if 0 <= entry_slot < 17:', 1)):
        assert s.count(old) == n, f'the converter has changed: {old}'
        s = s.replace(old, new)
    exec(compile(s, 'more', 'exec'), M.__dict__); usual = M.sanitize_glsl_stage
    def sanitize(text, stage, meta, *a, **k):
        if stage != 'fs' or not needs(meta): return usual(text, stage, meta, *a, **k)
        text, info = M.sanitize_more(text, stage, meta, *a, **k); text = one_place(text, info)
        assert not (over := [int(x) for x in re.findall(r'^layout\(binding = (\d+)\) uniform \w*sampler', text, re.M) if int(x) >= PLACES]), f'places {over}'
        info['more'] = info['tex_map'][16]; info['tex_map'] = info['tex_map'][:16]
        return lean.after(text), info
    M.sanitize_glsl_stage = sanitize
def whole(M):
    """the converter's own function, behind lean.py's"""
    f = M.sanitize_glsl_stage
    return next(c.cell_contents for c in f.__closure__ or () if getattr(c.cell_contents, '__name__', '') == 'sanitize_glsl_stage') if f.__name__ == 'sanitize' else f
def one_place(text, info):
    m = re.search(r'^layout\(binding = 18\) uniform usampler2D fsgmem_tex;\n', text, re.M)
    if not m: return text
    c = re.search(r'^layout\(binding = 17\) uniform usampler2D (cb(\d+)_tex);\n', text, re.M); assert c and info['cbuf_map'][int(c[2])] == 0x80 | 17 and info['cbuf_map'][17] == 0x80 | 18
    text = text.replace(m[0], '\n').replace(c[0], c[0].replace(c[1], 'fsgmem_tex')); info['cbuf_map'][17] = 0x80 | 17
    return re.sub(rf'\b{c[1]}\b', 'fsgmem_tex', text)       # (as many lines as before: the converter counts them)
