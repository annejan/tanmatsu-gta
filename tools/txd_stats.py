# txd_stats.py GTA3DIR: count texture formats and sizes in all TXDs (IMG archives + loose)
import sys, os, struct, collections
G = sys.argv[1]
def chunks(b, off, end):
    while off + 12 <= end:
        t, sz, ver = struct.unpack_from('<III', b, off)
        yield t, off + 12, off + 12 + sz
        off += 12 + sz
fmt = collections.Counter(); px = collections.Counter(); sizes = collections.Counter(); npot = 0; total = 0
def txd(b):
    global npot, total
    for t, s, e in chunks(b, 0, len(b)):
        if t != 0x16: continue
        for t2, s2, e2 in chunks(b, s, e):
            if t2 != 0x15: continue
            for t3, s3, e3 in chunks(b, s2, e2):
                if t3 != 1: continue
                plat, = struct.unpack_from('<I', b, s3)
                rf, alpha, w, h, depth, levels = struct.unpack_from('<IIHHBB', b, s3 + 8 + 64)
                base = rf & 0xF00; ext = rf & 0xF000
                name = {0x100:'1555',0x200:'565',0x300:'4444',0x500:'8888',0x600:'888',0x400:'LUM8'}.get(base, hex(base))
                if ext & 0x2000: name += '+PAL8'
                if ext & 0x4000: name += '+PAL4'
                fmt[name] += 1; px[name] += w * h; total += 1
                sizes[max(w, h)] += 1
                if (w & (w-1)) or (h & (h-1)): npot += 1
                break
def img(dirf, imgf):
    d = open(dirf, 'rb').read(); f = open(imgf, 'rb')
    for i in range(len(d) // 32):
        off, sz, name = struct.unpack_from('<II24s', d, i * 32)
        if name.split(b'\0')[0].lower().endswith(b'.txd'):
            f.seek(off * 2048); txd(f.read(sz * 2048))
img(f'{G}/models/gta3.dir', f'{G}/models/gta3.img')
for root, _, files in os.walk(G):
    for n in files:
        if n.lower().endswith('.txd'): txd(open(os.path.join(root, n), 'rb').read())
print('textures', total, 'non-pow2', npot)
for k, v in fmt.most_common(): print(f'{k:12} {v:6} {px[k]/1e6:7.2f} Mpx')
print('max side', sorted(sizes.items()))
