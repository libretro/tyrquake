#!/usr/bin/env python3
"""flies_check.py <prefix> <at> <after> <least> <most>: of what flies about
in the test game, from <prefix>0_... without it and <prefix>1_... with it.  At
one frame it is seen, and what of a box around it is not as it was is no less
and no more than so much; at the other it is gone."""
import sys

def differ(at):
    pics = []
    for n in '01':
        head = open('%s%s_%05d.ppm' % (sys.argv[1], n, at), 'rb').read().split(b'\n', 3)
        pics.append(head[3])
    w = int(head[1].split()[0])
    return [(i // 3 % w, i // 3 // w) for i in range(0, len(pics[0]), 3)
            if max(abs(pics[0][i + c] - pics[1][i + c]) for c in range(3)) > 9]

at, after = map(int, sys.argv[2:4])
least, most = map(float, sys.argv[4:6])
seen, left = differ(at), differ(after)
if not seen:
    sys.exit('nothing is seen')
xs, ys = [x for x, y in seen], [y for x, y in seen]
part = len(seen) / float((max(xs) - min(xs) + 1) * (max(ys) - min(ys) + 1))
print('%d pixels in %d,%d to %d,%d: %.2f; later %d'
      % (len(seen), min(xs), min(ys), max(xs), max(ys), part, len(left)))
sys.exit(not (len(seen) > 100 and least <= part <= most and len(left) < 20))
