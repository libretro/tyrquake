#!/usr/bin/env python3
"""mask_check.py <rasteriser.mask> <compute.mask> <pixels>: do both renderers
tell the upscaler of the same places that light comes through there?

A mask is a byte for each pixel.  The rasteriser's says how much of it there
is, and the compute renderer's where there is more than a tenth or so.  At
least so many pixels must be of both, and of what either has nine tenths."""
import sys

a, b = (open(n, "rb").read() for n in sys.argv[1:3])
both = sum(x > 25 and y > 0 for x, y in zip(a, b))
most = sum(x > 40 for x in a)              # (well over where the other begins)
far = sum(y > 0 and x < 10 for x, y in zip(a, b))
print("%d pixels of both; %d well seen in the first; %d only in the second"
      % (both, most, far))
sys.exit(not (len(a) == len(b) and both >= int(sys.argv[3])
              and both * 10 >= most * 9 and far * 10 <= both))
