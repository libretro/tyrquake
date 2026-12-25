#!/usr/bin/env python3
"""own_check.py <picture.ppm>: the tests' model (halflife_disc.py) has the
four colours of its skin, however dark, which Quake's palette has not."""
import sys

data = open(sys.argv[1], "rb").read().split(b"\n", 3)[3]
found = []
for want in ((250, 40, 40), (40, 230, 60), (60, 80, 250), (240, 230, 70)):
    n = 0
    for i in range(0, len(data), 3):
        got = data[i:i + 3]
        most = max(got)
        n += most > 60 and all(abs(g * max(want) - w * most) < 6 * most
                               for g, w in zip(got, want))
    found.append(n)
print("pixels of each colour:", found)
sys.exit(min(found) < 100)
