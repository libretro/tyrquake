#!/usr/bin/env python3
"""ripple_check.py <plain.ppm> <rippled.ppm>: a view 320 across from under
water, with r_waterwarp 0 and 1.  The second must be the first as
D_WarpScreen ripples it, at some point of the wave's cycle."""
import math, sys

W, H = 320, 192                     # (the view above the status bar)
def frame(name):
    head = open(name, 'rb').read().split(b'\n', 3)
    if head[1] != b'320 240':
        sys.exit('ripple_check: %s is not 320x240' % name)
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
