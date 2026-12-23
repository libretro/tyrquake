#!/usr/bin/env python3
"""lit_compare.py <prefix a> <prefix b>: two renderers filmed from one
fixed camera at a light that flickers (frames <prefix>_NNNNN.ppm).  The
view must go bright and dark, and on the same frames in both."""
import glob, sys

def series(prefix):
    out = []
    for name in sorted(glob.glob(prefix + '_*.ppm')):
        data = open(name, 'rb').read()
        head = data.split(b'\n', 3)
        w, h = (int(v) for v in head[1].split())
        px = head[3][:w * (h * 7 // 10) * 3]      # (not the status bar)
        out.append(sum(px) / float(len(px)))
    return out

a, b = series(sys.argv[1]), series(sys.argv[2])
if len(a) < 8 or len(a) != len(b):
    sys.exit('lit_compare: %d and %d frames' % (len(a), len(b)))
states = []
for s in (a, b):
    lo, hi = min(s), max(s)
    if hi - lo < 4.0:
        sys.exit('lit_compare: no flicker seen (%.1f to %.1f)' % (lo, hi))
    states.append([v > (lo + hi) / 2 for v in s])
# (the first frames go by while the view settles)
bad = [i for i in range(2, len(a)) if states[0][i] != states[1][i]]
if bad:
    print(' '.join('%.0f' % v for v in a))
    print(' '.join('%.0f' % v for v in b))
    sys.exit('lit_compare: lit and dark differ on %d of %d frames' % (len(bad), len(a)))
