#!/usr/bin/env python3
"""ripple_check.py <plain.ppm> <rippled.ppm> <large.ppm>: a view 320 across
from under water, with r_waterwarp 0 and 1.  The second must be the first as
D_WarpScreen ripples it, at some point of the wave's cycle.  The third is it
at twice the size: all of the view must be there."""
import math, sys

W, H = 320, 192                     # (the view above the status bar)
def frame(name, size=b'320 240'):
    head = open(name, 'rb').read().split(b'\n', 3)
    if head[1] != size:
        sys.exit('ripple_check: %s is not %s' % (name, size.decode()))
    return head[3]

plain, seen = frame(sys.argv[1]), frame(sys.argv[2])
# below what the console may still write at the top
spots = [(x, y) for y in range(60, H, 3) for x in range(0, W, 3)]

def apart(fetch):
    n = 0
    for x, y in spots:
        sx, sy = fetch(x, y)
        a, b = (sy * W + sx) * 3, (y * W + x) * 3
        n += abs(plain[a] - seen[b]) + abs(plain[a + 1] - seen[b + 1]) \
           + abs(plain[a + 2] - seen[b + 2])
    return n / float(len(spots) * 3)

still = apart(lambda x, y: (x, y))
best  = still
for phase in (i / 2.0 for i in range(256)):
    wave = [3.0 + 3.0 * math.sin((phase + i) * math.pi / 64.0) for i in range(128)]
    best = min(best, apart(lambda x, y: (
        int((x + wave[y & 127]) * W / (W + 6.0)), int((y + wave[x & 127]) * H / (H + 6.0)))))
print('off by %.2f as it is, %.2f rippled' % (still, best))
if still < 0.5 or best > still * 0.6:
    sys.exit('ripple_check: the view does not ripple')

large = frame(sys.argv[3], b'640 480')
# (of what is around it, so little that the ripple's own size is no matter)
def light(picture, w, x0, y0, size):
    return sum(sum(picture[((y0 + y) * w + x0 + x) * 3 + c] for c in range(3))
               for y in range(size) for x in range(size)) / float(3 * size * size)
off = [abs(light(seen, W, x, y, 16) - light(large, 2 * W, 2 * x, 2 * y, 32))
       for y in range(64, H - 16, 16) for x in range(0, W, 16)]
print('at twice the size off by %.2f' % (sum(off) / len(off)))
if sum(off) / len(off) > 2:
    sys.exit('ripple_check: at twice the size it is another view')
