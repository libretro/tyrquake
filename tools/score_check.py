#!/usr/bin/env python3
"""score_check.py <without.ppm> <with.ppm> [<software's with.ppm>]: the second
picture has a table of the score that the first has not: white letters, on a
panel of which every other dot is black.  And as many white dots as the
software renderer's, or the panel lies over the letters."""
import sys


def dots(name):
    data = open(name, 'rb').read().split(b'\n', 3)
    px = data[3]
    return list(zip(px[0::3], px[1::3], px[2::3]))


def white(a):
    return sum(min(p) >= 200 for p in a)


a, b = dots(sys.argv[1]), dots(sys.argv[2])
dark = sum(max(q) < 12 and max(p) >= 24 for p, q in zip(a, b))
letters = white(b) - white(a)
print('%d dots are dark now, %d white' % (dark, letters))
if dark < 1000 or letters < 40:
    sys.exit('score_check: there is no table')
if len(sys.argv) > 3 and abs(white(b) - white(dots(sys.argv[3]))) > letters // 10:
    sys.exit('score_check: not the letters that the software renderer has')
