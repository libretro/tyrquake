#!/usr/bin/env python3
"""panes_check.py <software.ppm> <gpu.ppm>: the tests' game after its
"test_panes" (halflife_game.c), 320 by 240: grates that are seen through, one
behind the other, right of the middle.  Those behind are there in both, by how
bright the picture is, 4 by 4 pixels at a time."""
import sys


def frame(name):
    head = open(name, "rb").read().split(b"\n", 3)
    if head[1] != b"320 240":
        sys.exit("panes_check: %s is not 320x240" % name)
    return head[3]


def bright(px, x, y):
    return sum(sum(px[((y + j) * 320 + x) * 3:((y + j) * 320 + x + 4) * 3])
               for j in range(4)) / 48


a, b = frame(sys.argv[1]), frame(sys.argv[2])
cells = [(x, y) for y in range(64, 204, 4) for x in range(184, 244, 4)]
off = [abs(bright(a, x, y) - bright(b, x, y)) for x, y in cells]
far = sum(d > 10 for d in off)
print("panes_check: %d of %d places differ, by %.1f at most" % (far, len(cells), max(off)))
sys.exit(far > 12)
