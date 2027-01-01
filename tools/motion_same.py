#!/usr/bin/env python3
"""motion_same.py <a.mv> <b.mv> <width> [most per cent] [all]: do two renderers hand
the same motion vectors to the upscaler?

Of every third pixel that either says to have moved and the first says
anything about (it is still where a picture is drawn over the view, and where
"all" are asked for that counts as well), no more
than so many may be half a pixel off; the camera must have moved."""
import struct
import sys

a, b = (open(n, "rb").read() for n in sys.argv[1:3])
w = int(sys.argv[3])
most = float(sys.argv[4]) if len(sys.argv) > 4 else 8.0
seen = off = 0
moved = []
for at in range(0, min(len(a), len(b)) // 8, 3):
    ax, ay = struct.unpack_from("<2f", a, at * 8)
    bx, by = struct.unpack_from("<2f", b, at * 8)
    if ax == 0.0 and ay == 0.0 and len(sys.argv) < 6:
        continue
    seen += 1
    moved.append(abs(bx) + abs(by))
    off += abs(ax - bx) > 0.5 or abs(ay - by) > 0.5
moved.sort()
middle = moved[len(moved) // 2] if moved else 0.0
print("%d pixels, half of them moved by %.1f or more, %.2f%% not alike"
      % (seen, middle, 100.0 * off / max(seen, 1)))
sys.exit(not (seen > len(a) // 8 // 3 // 3 and middle > 1.0
              and off * 100.0 <= most * seen))
