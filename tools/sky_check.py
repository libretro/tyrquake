#!/usr/bin/env python3
"""sky_check.py <picture.ppm> [own]: a view to the north, more or less
upwards, from the tests' level that is under the sky (hltest3), whose box
has four colours on each side (halflife_level.py).  Where the sky is seen
each has to be where it belongs.  own: in its own colours, not in the
nearest of Quake's."""
import math
import sys

SIDES = 6


def colour(side, right, low):
    """The quarter to the right or the left of a side's picture, and the
    lower or the upper"""
    return 40 + side * 40, 220 if right else 50, 220 if low else 50


def seen(d):
    """Which side is in a direction (east, north, up), and where in it"""
    x, y, z = d
    if abs(z) >= abs(x) and abs(z) >= abs(y):
        return (4, -y / z, -x / z) if z > 0 else (5, y / z, -x / z)
    if abs(x) >= abs(y):
        return (0, -y / x, z / x) if x > 0 else (1, -y / x, -z / x)
    return (2, x / y, z / y) if y > 0 else (3, x / y, -z / y)


if __name__ == "__main__":
    head = open(sys.argv[1], "rb").read().split(b"\n", 3)
    W, H = map(int, head[1].split())
    pic, own = head[3], len(sys.argv) > 2
    best = (0, 0, 0)
    for step in range(0, 90):
        up = math.radians(step)
        c, s = math.cos(up), math.sin(up)
        good = here = 0
        for v in range(H // 5, H // 2, 3):
            for u in range(1, W, 5):
                a, b = (u + 0.5 - W / 2) / (W / 2), (H / 2 - v - 0.5) / (W / 2)
                side, right, up = seen((a, c - b * s, s + b * c))
                if min(abs(right), abs(up)) < 0.04:
                    continue
                want = colour(side, right > 0, up < 0)
                got = pic[(v * W + u) * 3:(v * W + u) * 3 + 3]
                here += 1
                if own:
                    good += max(abs(p - q) for p, q in zip(got, want)) < 5
                else:
                    good += (got[1] > 128) == (want[1] > 128) and (got[2] > 128) == (want[2] > 128)
        best = max(best, (good / max(1, here), here, step))
    print("%.0f in a hundred of %d are as they should be, looking %d degrees up"
          % (best[0] * 100, best[1], best[2]))
    sys.exit(best[0] < (0.9 if own else 0.85))
