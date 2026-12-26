#!/usr/bin/env python3
"""font_check.py <frame.ppm>: the controls' page of the tests' Half-Life with
the letters of halflife_level.py.  The first thing on it has to be written in
those, each where the one before it ends, and in orange."""
import sys


def letter(c, big):
    """How wide the letter is in the tests' GFX.WAD, and the rows it fills"""
    return (5 + c % 9, 2, 13) if big else (3 + c % 6, 2, 8)


def main():
    TEXT = b"primary attack"

    d = open(sys.argv[1], "rb").read().split(b"\n", 3)
    W, H = map(int, d[1].split())
    scale = min(W // 320, H // 200)
    big, times = scale >= 2, max(1, scale // 2)
    x = 16 * scale + (W - 320 * scale) // 2
    y = 48 * scale + (8 * scale - (19 if big else 12) * times) // 2
    want = set()
    for c in TEXT:
        w, first, last = letter(c, big)
        if c > 32:
            want.update((u, v) for v in range(y + first * times, y + last * times)
                        for u in range(x + times, x + (w - 1) * times))
        x += w * times
    have = set()
    for v in range(46 * scale, 56 * scale):
        for u in range(W * 2 // 5):
            r, g, b = d[3][(v * W + u) * 3:(v * W + u) * 3 + 3]
            if r > 180 and 90 < g < 225 and b < 110:
                have.add((u, v))
    print("%d pixels, %d of them missing, %d elsewhere" % (len(want), len(want - have), len(have - want)))
    sys.exit(want != have)


if __name__ == "__main__":
    main()
