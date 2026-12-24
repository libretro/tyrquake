#!/usr/bin/env python3
"""frames_same.py <prefix a> <prefix b> [pixels]: the frames <prefix>_NNNNN.ppm of
two renderers are the same picture, to the bits RGB565 has (what the
software renderer hands over), but for so many pixels of a frame."""
import glob, sys

KEEP = (bytes(v >> 3 for v in range(256)), bytes(v >> 2 for v in range(256)))

def frame(name):
    data = open(name, 'rb').read().split(b'\n', 3)
    px = data[3]
    return data[1], [px[c::3].translate(KEEP[c == 1]) for c in range(3)]

names = sorted(glob.glob(sys.argv[1] + '_*.ppm'))
bad = 0
few = int(sys.argv[3]) if len(sys.argv) > 3 else 0
for name in names:
    other = sys.argv[2] + name[len(sys.argv[1]):]
    (size, a), (size2, b) = frame(name), frame(other)
    if size != size2:
        sys.exit('%s: %s against %s' % (other, size2, size))
    if a != b:
        off = sum(p != q for p, q in zip(zip(*a), zip(*b)))
        print('%s: %d pixels differ' % (other, off))
        bad += off > few
if bad or not names:
    sys.exit('frames_same: %d of %d frames differ' % (bad, len(names)))
