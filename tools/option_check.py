#!/usr/bin/env python3
"""option_check.py <plain.ppm> <changed.ppm> <how much>: an option must show
in the picture, by that much a colour byte in the mean."""
import sys

a, b = (open(n, 'rb').read().split(b'\n', 3)[3] for n in sys.argv[1:3])
off = sum(abs(x - y) for x, y in zip(a, b)) / float(len(a))
print('changed by %.3f' % off)
if len(a) != len(b) or off < float(sys.argv[3]):
    sys.exit('option_check: that is not to be seen')
