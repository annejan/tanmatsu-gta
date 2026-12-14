#!/usr/bin/env python3
"""Estimate GTA 3 streaming working set and triangle load per position.

For sample positions, take every IPL instance whose IDE draw distance
reaches the position (the game's own visibility rule, before frustum
culling), then sum the unique DFF and TXD sizes from gta3.img and the
triangles of every visible instance.
"""
import math, os, random, re, struct, sys, collections

G = sys.argv[1]
SCALE = float(sys.argv[2]) if len(sys.argv) > 2 else 1.0  # draw distance scale


def path(p):
    # case-insensitive path resolve
    cur = G
    for part in re.split(r'[\\/]', p):
        low = part.lower()
        for e in os.listdir(cur):
            if e.lower() == low:
                cur = os.path.join(cur, e)
                break
        else:
            return None
    return cur


# IMG directory
img = open(path('models/gta3.img'), 'rb')
dirb = open(path('models/gta3.dir'), 'rb').read()
entries = {}
for i in range(len(dirb) // 32):
    off, size, nm = struct.unpack('<II24s', dirb[i * 32:i * 32 + 32])
    entries[nm.split(b'\0')[0].decode().lower()] = (off * 2048, size * 2048)


def dff_tris(name):
    e = entries.get(name + '.dff')
    if not e:
        return 0
    img.seek(e[0]); data = img.read(e[1])
    tris = 0
    # walk all chunks looking for Geometry (0x0F) whose first child is Struct
    def walk(buf, pos, end):
        nonlocal tris
        while pos + 12 <= end:
            t, s, _v = struct.unpack_from('<III', buf, pos)
            body = pos + 12
            if t == 0x0F and body + 12 + 16 <= len(buf):
                st, ss, _ = struct.unpack_from('<III', buf, body)
                if st == 0x01:
                    _fmt, nt, nv, nm = struct.unpack_from('<IIII', buf, body + 12)
                    tris += nt
            elif t in (0x10, 0x1A, 0x0E):  # clump, geometry list, frame list
                walk(buf, body, min(body + s, end))
            pos = body + s
    walk(data, 0, len(data))
    return tris


dat = open(path('data/gta3.dat'), errors='ignore').read().splitlines()
objs = {}
for line in dat:
    if line.startswith('IDE '):
        sect = None
        for l in open(path(line[4:].strip()), errors='ignore'):
            l = l.split('#')[0].strip()
            if not l:
                continue
            if l in ('objs', 'tobj', 'peds', 'cars', 'hier', 'path', '2dfx'):
                sect = l; continue
            if l == 'end':
                sect = None; continue
            if sect in ('objs', 'tobj'):
                f = [x.strip() for x in l.split(',')]
                mid, model, txd, n = int(f[0]), f[1].lower(), f[2].lower(), int(f[3])
                dists = [float(x) for x in f[4:4 + n]]
                objs[mid] = (model, txd, max(dists))

inst = []
for line in dat:
    if line.startswith('IPL '):
        p = path(line[4:].strip())
        if not p or p.lower().endswith('.zon'):
            continue
        sect = None
        for l in open(p, errors='ignore'):
            l = l.split('#')[0].strip()
            if l in ('inst', 'zone', 'cull', 'pick'):
                sect = l; continue
            if l == 'end':
                sect = None; continue
            if sect == 'inst' and l:
                f = [x.strip() for x in l.split(',')]
                mid = int(f[0])
                if mid in objs:
                    inst.append((mid, float(f[2]), float(f[3]), float(f[4])))

tricache = {}
def tris(model):
    if model not in tricache:
        tricache[model] = dff_tris(model)
    return tricache[model]

print(f'{len(objs)} objects, {len(inst)} instances, draw distance x{SCALE}')
allm = {objs[i][0] for i, *_ in inst}
allt = {objs[i][1] for i, *_ in inst}
sz = lambda n: entries.get(n, (0, 0))[1]
print('whole map: dff %.1f MB, txd %.1f MB' % (sum(sz(m + '.dff') for m in allm) / 2**20,
                                              sum(sz(t + '.txd') for t in allt) / 2**20))

random.seed(1)
pts = random.sample([(x, y) for i, x, y, z in inst if not objs[i][0].startswith('lod')], 40)
rows = []
for (px, py) in pts:
    vis = [(i, x, y) for i, x, y, z in inst
           if math.hypot(x - px, y - py) < objs[i][2] * SCALE]
    models = {objs[i][0] for i, *_ in vis}
    txds = {objs[i][1] for i, *_ in vis}
    dff = sum(sz(m + '.dff') for m in models)
    txd = sum(sz(t + '.txd') for t in txds)
    tri = sum(tris(objs[i][0]) for i, *_ in vis)
    rows.append((dff + txd, dff, txd, len(vis), len(models), tri))

rows.sort()
M = 2**20
for label, r in (('min', rows[0]), ('median', rows[len(rows) // 2]),
                 ('p90', rows[int(len(rows) * .9)]), ('max', rows[-1])):
    print(f'{label:6} dff+txd {r[0]/M:5.1f} MB (dff {r[1]/M:4.1f}, txd {r[2]/M:4.1f})'
          f'  instances {r[3]:5}  models {r[4]:4}  tris(360 deg) {r[5]:7}')
