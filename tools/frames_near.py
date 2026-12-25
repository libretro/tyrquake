#!/usr/bin/env python3
"""frames_near.py <a.ppm> <b.ppm> [percent]: two renderers' pictures of one
thing.  How they round and filter may differ; more than so many in a
hundred pixels (1) that are plainly another colour may not."""
import sys


def frame(name):
    data = open(name, "rb").read().split(b"\n", 3)
    return data[1], data[3]


(size, a), (size2, b) = frame(sys.argv[1]), frame(sys.argv[2])
if size != size2:
    sys.exit("%s against %s" % (size, size2))
far = set(i // 3 for i, (p, q) in enumerate(zip(a, b)) if abs(p - q) > 48)
part = 300.0 * len(far) / len(a)
print("%.2f in a hundred pixels are plainly different" % part)
sys.exit(part > (float(sys.argv[3]) if len(sys.argv) > 3 else 1.0))
