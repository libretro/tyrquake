#!/usr/bin/env python3
"""motion_check.py <before.ppm> <now.ppm> <now.mv> [pixels [part [log]]]: do the motion
vectors handed to the upscaler say where things were?

Of two frames filmed with the camera still, every pixel said to have moved
is fetched from the first by its vector: libretro.h has them as the way
from where a thing is to where it was, in pixels.  At least that many
pixels must be said to have moved, and the fetched ones must be much
nearer to what the second frame shows than those that did not move would
have been: off by no more than that part of it, three quarters if not said
(more for glass, through which what stands still is seen as well).  Of things
a pixel or two large it matters that an upscaler has each frame moved by a part
of a pixel, which the vectors leave out: the frontend's log has it ("upscaler
jitter").  Each of the three names may be as many with commas, which are
judged as one."""
import re
import struct
import sys


def picture(name):
    head = open(name, "rb").read().split(b"\n", 3)
    w, h = (int(v) for v in head[1].split())
    return w, h, head[3]


least = int(sys.argv[4]) if len(sys.argv) > 4 else 500
part = float(sys.argv[5]) if len(sys.argv) > 5 else 0.75
told = None
if len(sys.argv) > 6:
    told = {int(f): (float(x), float(y)) for f, x, y in
            re.findall(r"upscaler jitter (\d+) (\S+) (\S+)", open(sys.argv[6], errors="replace").read())}
moved = followed = still = 0
for first, second, vectors in zip(*(n.split(",") for n in sys.argv[1:4])):
    w, h, before = picture(first)
    _, _, now = picture(second)
    raw = open(vectors, "rb").read()
    off_x = off_y = 0.0
    if told:
        then, here = (told[int(re.search(r"_(\d+)\.ppm$", n).group(1))] for n in (first, second))
        off_x, off_y = then[0] - here[0], then[1] - here[1]
    for y in range(h * 4 // 5):                 # (not the status bar)
        row = struct.unpack_from("<%df" % (w * 2), raw, y * w * 8)
        for x in range(w):
            dx, dy = row[x * 2], row[x * 2 + 1]
            if abs(dx) < 0.5 and abs(dy) < 0.5:
                continue
            sx = min(max(int(x + dx + off_x + 0.5), 0), w - 1)
            sy = min(max(int(y + dy + off_y + 0.5), 0), h - 1)
            a, b, c = (y * w + x) * 3, (sy * w + sx) * 3, (y * w + x) * 3
            moved += 1
            for k in range(3):
                followed += abs(now[a + k] - before[b + k])
                still += abs(now[a + k] - before[c + k])
print("%d pixels moved: off by %.1f with their motion, %.1f without"
      % (moved, followed / 3.0 / max(moved, 1), still / 3.0 / max(moved, 1)))
sys.exit(0 if moved >= least and followed < still * part else 1)
