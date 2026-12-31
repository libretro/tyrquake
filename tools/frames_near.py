#!/usr/bin/env python3
"""frames_near.py <a.ppm> <b.ppm> [percent [off [x,y,width,height]]]: two
renderers' pictures of one thing.  How they round and filter may differ;
more than so many in a hundred pixels (1), of all or of those in a box, that
are plainly another colour (off by more than 48) may not."""
import sys


def frame(name):
    data = open(name, "rb").read().split(b"\n", 3)
    return data[1], data[3]


(size, a), (size2, b) = frame(sys.argv[1]), frame(sys.argv[2])
if size != size2:
    sys.exit("%s against %s" % (size, size2))
width, height = (int(n) for n in size.split())
off = int(sys.argv[4]) if len(sys.argv) > 4 else 48
x, y, w, h = ((int(n) for n in sys.argv[5].split(",")) if len(sys.argv) > 5
              else (0, 0, width, height))
rows = [slice((v * width + x) * 3, (v * width + x + w) * 3) for v in range(y, y + h)]
a, b = (b"".join(p[r] for r in rows) for p in (a, b))
far = set(i // 3 for i, (p, q) in enumerate(zip(a, b)) if abs(p - q) > off)
part = 300.0 * len(far) / len(a)
print("%.2f in a hundred pixels are plainly different" % part)
sys.exit(part > (float(sys.argv[3]) if len(sys.argv) > 3 else 1.0))
