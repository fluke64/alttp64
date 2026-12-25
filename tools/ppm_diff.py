#!/usr/bin/env python3
"""Compare two PPM (P6) frames: count differing pixels, bounding box, and the most common colour pairs.
usage: ppm_diff.py A.ppm B.ppm [--png OUT.png]  (OUT shows A, B and the difference mask side by side, 2x)"""
import collections, sys, zlib, struct

def read_ppm(p):
    d = open(p, 'rb').read()
    parts = d.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]

def write_png(path, w, h, rgb):
    raw = b''.join(b'\x00' + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    def chunk(t, data): return struct.pack('>I', len(data)) + t + data + struct.pack('>I', zlib.crc32(t + data) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                           chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))

w, h, a = read_ppm(sys.argv[1]); _, _, b = read_ppm(sys.argv[2])
diff = []
pairs = collections.Counter()
for i in range(w * h):
    pa, pb = a[i*3:i*3+3], b[i*3:i*3+3]
    if pa != pb:
        diff.append(i); pairs[(pa.hex(), pb.hex())] += 1
if not diff:
    print('identical'); sys.exit(0)
xs = [i % w for i in diff]; ys = [i // w for i in diff]
print('%d pixels differ, x %d-%d, y %d-%d; rows: %d' % (len(diff), min(xs), max(xs), min(ys), max(ys), len(set(ys))))
for (pa, pb), n in pairs.most_common(6):
    print('  %6d  A #%s  B #%s' % (n, pa, pb))
if '--png' in sys.argv:
    out = sys.argv[sys.argv.index('--png') + 1]
    s = 2; W = w * 3 * s
    mask = set(diff)
    rows = bytearray()
    for y in range(h * s):
        sy = y // s
        row = bytearray()
        for panel in range(3):
            for x in range(w * s):
                i = sy * w + x // s
                if panel == 0: px = a[i*3:i*3+3]
                elif panel == 1: px = b[i*3:i*3+3]
                else: px = b'\xff\x00\xff' if i in mask else bytes(c // 3 for c in a[i*3:i*3+3])
                row += px
        rows += row
    write_png(out, W, h * s, bytes(rows))
