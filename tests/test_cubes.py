"""tools/m6/cubes.py: test_cubes.py <build/m6>, after tools/m6/latte.py. Looks at every compiled pair in latte.json.
1. ports()'s rule about reading registers must agree with the compiler: every group it made has to pass. 2. After fix(), nothing takes a cube
result from PV any more. Copyright (C) 2026 ZLAU contributors. GPL-3.0-or-later: see LICENSE."""
import json, sys; from concurrent.futures import ProcessPoolExecutor; from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools/m6')); import cubes as Q
def look(f):
    b = Path(f).read_bytes(); groups = bad = lookups = pv = 0
    for start, _ in Q.programs(b):
        for C in Q.clauses(b, start):
            for i, G in enumerate(C):
                groups += 1; u = Q.scalar(G)
                if not Q.fits(G, u, [min(o.y >> 18 & 7, 3 if t else 5) for (_, o), t in zip(G, u)]): bad += 1
                if any(o.op == Q.CUBE for _, o in G):
                    lookups += 1
                    if i + 1 < len(C): pv += any(s == Q.PV for _, o in C[i + 1] for s, _ in o.sources())
    return groups, bad, lookups, pv
if __name__ == '__main__':
    files = sorted({r['gsh_path'] for r in json.loads((Path(sys.argv[1]) / 'latte.json').read_text()) if r['ok']})
    with ProcessPoolExecutor() as ex: groups, bad, lookups, pv = map(sum, zip(*ex.map(look, files, chunksize=32)))
    print(f'{len(files)} compiled pairs, {groups} groups: {bad} break the rule about reading registers; {lookups} cube lookups, {pv} still read through PV')
    sys.exit(bool(bad or pv or not lookups))
