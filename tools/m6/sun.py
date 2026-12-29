"""A second version of the programs for light, for places where only the sun shines.
The game cuts the screen into tiles and gives each a list of the lamps that reach it; a program goes through the list of its tile. When the first lamp is the sun and no other one is on, every list is the same:
one lamp, number 0, of the kind that shines everywhere (kind 0). Then nothing has to be looked up, there is no loop, and the parts for bulbs and cones are never reached. The sums that are left are the same
ones in the same order. The game (draw_wiiu.c) uses this version only when that is so.
Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import re
class No(Exception): pass
def need(x, why):
    if not x: raise No(why)
    return x
LIST, COUNT = '81', '82'                                        # rows of the driver's constants: where the lists are, where the number of lamps in each
def sun(t):
    """text of a pixel program, as it goes to the compiler -> (the text for the sun alone, the block the lamps are in)"""
    L = t.split('\n'); row = None; got = {}
    for i, l in enumerate(L):
        m = re.search(r'\bcb0\[(\d+)\]\[0\]', l)
        if m and 'uint t2 = ' in l: row = m[1]
        m = re.match(r'(\s*)if \(ok\) (\w+) = GMR\(\(ga\.x >> 2u\) \+ 0u\); else (\w+) = 0u;$', l)
        if not m: need('GMR(' not in l or l.startswith('#define'), 'another way of reading a list'); continue
        need(m[2] == m[3] and row in (LIST, COUNT) and row not in got, 'other lists'); got[row] = i, m[2]; L[i] = f'{m[1]}{m[2]} = {"1u" if row == COUNT else "0u"};'; row = None
    need(len(got) == 2, 'no list of lamps')
    F = [i for i, l in enumerate(L) if re.match(r'\s*for \(int guard\d+ = 0; guard\d+ < 128', l)]
    a = need([i for i in F if i > got[COUNT][0]], 'no loop')[0]; pad = re.match(r'\s*', L[a])[0]; e = next(k for k in range(a + 1, len(L)) if L[k] == pad + '}')
    need(a < got[LIST][0] < e, 'the list is read elsewhere'); count, lamp = got[COUNT][1], got[LIST][1]
    need(any(f'(int({count}) <= int(0u))' in l for l in L[got[COUNT][0]:a]), 'the number of lamps is not looked at')
    B = L[a + 1:e]; out = []; k = 0; left = []
    while k < len(B):                                           # out with: end of the list (-1), another round, the end of a round
        if B[k].startswith(pad + '  if (') and B[k].endswith('{') and B[k + 1].strip() in ('break;', 'continue;') and B[k + 2] == pad + '  }':
            left.append((B[k + 1].strip(), '\n'.join(B[max(0, k - 3):k]))); k += 3
        elif B[k] == pad + '  break;': left.append(('end', '')); k += 1
        else: out.append(B[k]); k += 1
    need([x for x, _ in left] == ['break;', 'continue;', 'end'], 'another loop'); need(f'(int({lamp}) == int(0xffffffffu))' in left[0][1], 'another end of the list')
    q = need(re.search(r'\(int\((\w+)\) >= int\(' + count + r'\)\); bool pp = true;\n\s*(\w+) = cmp && pp;', left[1][1]), 'another question for the next round')
    n = q[1]; need(B[[i for i, l in enumerate(B) if l.strip() == 'continue;'][0] - 1].strip() == f'if (!{q[2]}) {{', 'another question for the next round')        # the round's number
    need([l.strip() for l in L[got[COUNT][0]:a] if re.match(rf'\s*{n} = ', l)][-1:] == [f'{n} = 0u;'], 'the rounds do not start at 0')
    need(re.search(rf'_u64_add\(_u64\(uint\({n}\)\), _u64\(uint\(0x00000001u\)\)\);\n\s*{n} = sum\.x;', '\n'.join(B)) and len(re.findall(rf'\n\s*{n} = ', '\n'.join(B))) == 1, 'the rounds are counted otherwise')
    need(not any(re.search(r'\b(break|continue);', l) for l in out if not l.startswith(pad + '    ')), 'something of the loop is left')
    need(not re.search(rf'\n\s*{count} = ', '\n'.join(L[got[COUNT][0] + 1:e])), 'the number of lamps changes')
    body = '\n'.join(out); first = need(re.search(r'_cbl_cb(\d+)\(uint\(int\((\w+)\) >> 4\) \+ 0u\)\[0\]', body), 'no kind'); block, place = first[1], first[2]
    set_ = [m.start() for m in re.finditer(rf'\n\s*{place} = ', body)]; end = max(m.start() for m in re.finditer(rf'_cbl_cb{block}\(uint\(int\({place}\) >> 4\) \+ 0u\)\[0\]', body))
    need('uint xb = (0x90u >> 0)' in body[:first.start()] and not any(first.start() < s < end for s in set_), 'the lamp changes')
    body = re.sub(rf'_cbl_cb{block}\(uint\(int\({place}\) >> 4\) \+ 0u\)\[0\]', '0u', body)
    return '\n'.join(L[:a] + [pad + '{', body, pad + '}'] + L[e + 1:]), int(block)
