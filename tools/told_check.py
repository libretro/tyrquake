#!/usr/bin/env python3
"""told_check.py WHAT <without.ppm> <with.ppm> [<another.ppm>]: pictures of the
test game at 320x240, without what it was told and with it."""
import sys

W, H = 320, 240

def frame(name):
    head = open(name, 'rb').read().split(b'\n', 3)
    assert head[1] == b'320 240', name
    return head[3]

def mean(p, x0, y0, x1, y1):
    n = float((x1 - x0) * (y1 - y0))
    return [sum(p[(y * W + x) * 3 + c] for y in range(y0, y1) for x in range(x0, x1)) / n
            for c in range(3)]

def differ(a, b, x0=0, y0=0, x1=W, y1=H):
    return [(x, y) for y in range(y0, y1) for x in range(x0, x1)
            if max(abs(a[(y * W + x) * 3 + c] - b[(y * W + x) * 3 + c]) for c in range(3)) > 9]

what, pics = sys.argv[1], [frame(n) for n in sys.argv[2:]]
if what == 'light':         # a red one, on the walls
    was, now = (mean(p, 240, 60, 320, 200) for p in pics)
    more = [n - w for w, n in zip(was, now)]
    print('more by %.1f %.1f %.1f' % tuple(more))
    ok = more[0] > 12 and more[0] > 3 * max(more[1:])
elif what == 'models':      # the boxes are lit and the walls are not
    boxes, all_ = len(differ(*pics, 130, 90, 190, 190)), len(differ(*pics))
    print('%d of the boxes, %d of all else' % (boxes, all_ - boxes))
    ok = boxes > 1000 and all_ - boxes < 50
elif what == 'aim':         # the square in the middle has gone up and to the left
    moved = differ(pics[0], pics[1], 100, 80, 200, 200)
    a, b = [p for p in moved if p[0] >= 147], [p for p in moved if p[0] < 147]
    x, y = (sum(p[i] for p in b) / max(len(b), 1.0) - sum(p[i] for p in a) / max(len(a), 1.0)
            for i in (0, 1))
    print('%d and %d, moved by %.1f, %.1f' % (len(a), len(b), x, y))
    ok = len(a) > 20 and len(b) > 20 and -34 < x < -22 and -34 < y < -22
elif what == 'quake':       # it is another view, and the next frame's is nearly the same
    far, step = (len(differ(pics[a], pics[b])) for a, b in ((0, 1), (1, 2)))
    print('%d of the view moved, %d with the next frame' % (far, step))
    ok = far > 4000 and step < far * 0.6
elif what == 'belt':        # it goes by, and is where it was after a second
    gone, back = (len(differ(pics[1], pics[n], 0, 0, 120, H)) for n in (2, 3))
    print('%d went by, %d are not back' % (gone, back))
    ok = gone > 1500 and back < 100
elif what == 'holo':        # the boxes shine: brighter than they were
    was, now = (sum(mean(p, 138, 136, 180, 180)) for p in pics)
    print('%.0f, and %.0f' % (was, now))
    ok = now > was * 1.3
elif what == 'swell':       # the box has grown, towards who looks: it is wider
    grown = differ(*pics)
    left, right = (sum(136 <= p[1] < 180 and a <= p[0] < b for p in grown) / 44.0
                   for a, b in ((90, 137), (182, 230)))
    print('by %.1f and %.1f' % (left, right))
    ok = left > 2 and right > 2
elif what == 'whole':       # water with no holes in it
    holes = sum(max(pics[0][(y * W + x) * 3:(y * W + x) * 3 + 3]) < 4
                for y in range(85, 135) for x in range(10, 310))
    print('%d black' % holes)
    ok = holes < 300
elif what == 'sign':        # (the wall is much like it)
    seen = len(differ(*pics, 2, 70, 32, 150))
    print('%d of 2400 of the sign' % seen)
    ok = seen > 500
elif what == 'tank':        # (without the gate) its sides are not there: the boxes are
    sides = len(differ(*pics, 130, 95, 190, 140))
    print('%d of what is behind it' % sides)
    ok = sides < 60
elif what == 'water':       # what is seen from in it has its colour
    r, g, b = mean(pics[1], 0, 0, W, 200)
    print('%.0f %.0f %.0f' % (r, g, b))
    ok = b > 60 and b > 1.5 * max(r, g)
elif what == 'blood':       # red, in a cloud
    red = [(x, y) for x, y in differ(*pics) if pics[1][(y * W + x) * 3]
           > 2 * max(pics[1][(y * W + x) * 3 + 1:(y * W + x) * 3 + 3])]
    print('%d of it' % len(red))
    ok = len(red) > 2000
elif what == 'flame':       # it is there and gone at once
    lit = [(x, y) for x, y in differ(pics[1], pics[2], 90, 60, 135, 115)
           if sum(pics[1][(y * W + x) * 3:(y * W + x) * 3 + 3])
           > sum(pics[2][(y * W + x) * 3:(y * W + x) * 3 + 3]) + 180]
    print('%d lit' % len(lit))
    ok = len(lit) > 100
else:                       # the gun is there, all of its face
    face = len(differ(*pics, 100, 204, 316, 238)) / float(216 * 34)
    print('%.2f of it' % face)
    ok = face > 0.97
sys.exit(not ok)
