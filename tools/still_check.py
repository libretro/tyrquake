#!/usr/bin/env python3
"""still_check.py <log> <prefix> <first> <last>: does a picture that stands
still do so for an upscaler?

That one has every frame moved by a part of a pixel, which the frontend's log
has ("upscaler jitter <frame> <x> <y>"), and takes it off again: what does not
go along shakes.  Here the eye and all else stand still.  Of the level above,
of the gun in hand and of the status bar below, each frame is off the mean of all by as much as
the log says, and the motion vectors (.mv) are none."""
import array
import re
import sys

log, prefix, first, last = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
told = {int(f): (float(x), float(y)) for f, x, y in
        re.findall(r"upscaler jitter (\d+) (\S+) (\S+)", open(log, errors="replace").read())}
frames = range(first, last + 1)


def grey(name):
    head = open(name, "rb").read().split(b"\n", 3)
    w, h = (int(v) for v in head[1].split())
    p = head[3]
    return w, h, [p[i] + p[i + 1] + p[i + 2] for i in range(0, w * h * 3, 3)]


bad = False
pictures = [grey("%s_%05d.ppm" % (prefix, f)) for f in frames]
w, h = pictures[0][:2]
mean = [sum(v) / len(pictures) for v in zip(*(p[2] for p in pictures))]
middle = [sum(told[f][k] for f in frames) / len(frames) for k in (0, 1)]
for what, top_row, end_row, left, right in (
        ("the view", 20, h * 5 // 8, 2, w - 2), ("the gun", h * 5 // 8, h * 25 // 32, w * 29 // 64, w * 35 // 64),
        ("the status bar", h * 9 // 10, h - 2, 2, w - 2)):
    at = [y * w + x for y in range(top_row, end_row) for x in range(left, right)]
    gx = [(mean[i + 1] - mean[i - 1]) / 2 for i in at]
    gy = [(mean[i + w] - mean[i - w]) / 2 for i in at]
    xx, xy, yy = (sum(a * b for a, b in zip(p, q)) for p, q in ((gx, gx), (gx, gy), (gy, gy)))
    goes = is_told = off = 0.0
    for f, (_, _, now) in zip(frames, pictures):
        d = [mean[i] - now[i] for i in at]
        dx = sum(a * b for a, b in zip(gx, d))
        dy = sum(a * b for a, b in zip(gy, d))
        part = xx * yy - xy * xy
        x, y = (yy * dx - xy * dy) / part, (xx * dy - xy * dx) / part
        jx, jy = told[f][0] - middle[0], told[f][1] - middle[1]
        goes += x * jx + y * jy
        is_told += jx * jx + jy * jy
        off = max(off, abs(x - jx), abs(y - jy))
    print("%s goes %.2f of the way, and is off by %.2f at most" % (what, goes / is_told, off))
    bad |= not 0.7 < goes / is_told < 1.4
    bad |= what != "the view" and off > 0.2     # (that has edges of texels)
for f in frames:
    try:
        v = array.array("f", open("%s_%05d.mv" % (prefix, f), "rb").read())
    except FileNotFoundError:
        continue
    far = max(max(v), -min(v))
    print("frame %d: it is said to move by %.4f" % (f, far))
    bad |= far > 0.002
sys.exit(bad)
