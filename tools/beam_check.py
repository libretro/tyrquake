#!/usr/bin/env python3
"""beam_check.py <without.ppm> <with.ppm>: the tests' game without and with
its "test_beam" or "test_laser" (halflife_game.c), 320 by 240: a band of green light right
across the middle, whole, added to what is there.  (In Quake's palette its
edges are ragged.)"""
import sys


def frame(name):
    head = open(name, "rb").read().split(b"\n", 3)
    if head[1] != b"320 240":
        sys.exit("beam_check: %s is not 320x240" % name)
    return head[3]


a, b = frame(sys.argv[1]), frame(sys.argv[2])
across, darker, thick = [], 0, []
for x in range(320):
    rows = []
    for y in range(240):
        i = (y * 320 + x) * 3
        if b[i + 1] > a[i + 1] + 24:
            rows.append(y)
        darker += any(b[i + c] < a[i + c] - 24 for c in range(3))
    if rows:
        across.append(x)
        thick.append(len(rows))
if not across:
    sys.exit("beam_check: nothing is there")
print("columns %d to %d, %d of them, %d to %d thick, %d darker" % (
    across[0], across[-1], len(across), min(thick), max(thick), darker))
sys.exit(not (len(across) == across[-1] - across[0] + 1 and 150 < len(across) < 230
              and 4 <= min(thick) and max(thick) <= 20 and darker < 2000))
