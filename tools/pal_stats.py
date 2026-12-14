# pal_stats.py GTA3DIR: PAL8 palette usage and duplicates in gta3.img TXDs
import sys, struct, collections, hashlib
G = sys.argv[1]
def chunks(b, off, end):
    while off + 12 <= end:
        t, sz, ver = struct.unpack_from('<III', b, off)
        yield t, off + 12, off + 12 + sz
        off += 12 + sz
used = []; hashes = collections.Counter(); usedhash = collections.Counter(); n = 0
def txd(b):
    global n
    for t, s, e in chunks(b, 0, len(b)):
        if t != 0x16: continue
        for t2, s2, e2 in chunks(b, s, e):
            if t2 != 0x15: continue
            for t3, s3, e3 in chunks(b, s2, e2):
                if t3 != 1: continue
                rf, alpha, w, h, depth, levels = struct.unpack_from('<IIHHBB', b, s3 + 8 + 64)
                if not (rf & 0x2000): break
                base = s3 + 88
                pal = b[base:base+1024]
                size, = struct.unpack_from('<I', b, base + 1024)
                idx = b[base+1028:base+1028+w*h]
                mx = max(idx) + 1 if idx else 0
                used.append(mx); n += 1
                hashes[hashlib.md5(pal).digest()] += 1
                usedhash[hashlib.md5(pal[:mx*4]).digest()] += 1
                break
d = open(f'{G}/models/gta3.dir', 'rb').read(); f = open(f'{G}/models/gta3.img', 'rb')
for i in range(len(d) // 32):
    off, sz, name = struct.unpack_from('<II24s', d, i * 32)
    if name.split(b'\0')[0].lower().endswith(b'.txd'):
        f.seek(off * 2048); txd(f.read(sz * 2048))
used.sort()
print('PAL8 textures', n, 'distinct palettes', len(hashes), 'distinct used-part', len(usedhash))
print('entries used p10/p50/p90', used[n//10], used[n//2], used[9*n//10], 'mean', sum(used)/n)
