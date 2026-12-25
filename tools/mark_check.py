#!/usr/bin/env python3
"""mark_check.py <without.ppm> <with.ppm>: the tests' game without and with
its "test_mark" (halflife_game.c), 320 by 240: a red square with its edge
left out is on the wall above the way on, lit as that is, and all else is as
it was."""
import sys


def frame(name):
    head = open(name, "rb").read().split(b"\n", 3)
    if head[1] != b"320 240":
        sys.exit("mark_check: %s is not 320x240" % name)
    return head[3]


a, b = frame(sys.argv[1]), frame(sys.argv[2])
spots = [i for i in range(320 * 240) if max(
    abs(a[i * 3 + c] - b[i * 3 + c]) for c in range(3)) > 12]
if not spots:
    sys.exit("mark_check: nothing is there")
x0, x1 = min(i % 320 for i in spots), max(i % 320 for i in spots)
y0, y1 = min(i // 320 for i in spots), max(i // 320 for i in spots)
red = sum(b[i * 3] > 2 * max(b[i * 3 + 1], b[i * 3 + 2]) for i in spots)
box = (x1 - x0 + 1) * (y1 - y0 + 1)
print("%d changed, %d of them red, in %d..%d by %d..%d" % (len(spots), red, x0, x1, y0, y1))
sys.exit(not (2300 < len(spots) < 3300 and red > 0.95 * len(spots) and len(spots) > 0.95 * box
              and 115 < x0 and x1 < 205 and 18 < y0 and y1 < 72))
