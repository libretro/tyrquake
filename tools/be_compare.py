#!/usr/bin/env python3
"""be_compare.py: a big-endian run against a little-endian one.

  be_compare.py frame A.ppm B.ppm     pictures alike (floats round apart)
  be_compare.py shade A.ppm B.ppm     the same but for how a colour rounds
  be_compare.py light A.ppm B.ppm     and for the shape of a moving light
  be_compare.py wav   BE.wav LE.wav   16-bit sound alike, BE's samples swapped

Exit 0 when at most one pixel in a hundred differs, or one sample in a
thousand and none by more than 2; for shade, when at most one pixel in ten
thousand is off by more than 16; for light, one in a thousand by more
than 32 (the lightmap stretches a light along a slope).
"""
import struct
import sys


def frame(a, b):
    da = open(a, "rb").read().split(b"\n", 3)
    db = open(b, "rb").read().split(b"\n", 3)
    if da[1] != db[1] or len(da[3]) != len(db[3]):
        print("sizes differ")
        return 1
    pa, pb = da[3], db[3]
    n = len(pa) // 3
    bad = sum(1 for i in range(0, n * 3, 3) if pa[i:i + 3] != pb[i:i + 3])
    print("%d of %d pixels differ" % (bad, n))
    return 0 if bad * 100 <= n else 1


def shade(a, b, share=10000, off=16):
    da = open(a, "rb").read().split(b"\n", 3)
    db = open(b, "rb").read().split(b"\n", 3)
    if da[1] != db[1] or len(da[3]) != len(db[3]):
        print("sizes differ")
        return 1
    n = len(da[3]) // 3
    bad = len({i // 3 for i, (x, y) in enumerate(zip(da[3], db[3])) if abs(x - y) > off})
    print("%d of %d pixels are off by more than %d" % (bad, n, off))
    return 0 if bad * share <= n else 1


def light(a, b):
    return shade(a, b, 1000, 32)


def wav(be, le):
    a = open(be, "rb").read()[44:]
    b = open(le, "rb").read()[44:]
    if len(a) != len(b) or not a:
        print("lengths differ")
        return 1
    n = len(a) // 2
    sa = struct.unpack(">%dh" % n, a[:n * 2])
    sb = struct.unpack("<%dh" % n, b[:n * 2])
    bad = 0
    worst = 0
    for x, y in zip(sa, sb):
        if x != y:
            bad += 1
            worst = max(worst, abs(x - y))
    print("%d of %d samples differ, by %d at most" % (bad, n, worst))
    return 0 if bad * 1000 <= n and worst <= 2 else 1


if __name__ == "__main__":
    checks = {"frame": frame, "shade": shade, "light": light, "wav": wav}
    if len(sys.argv) != 4 or sys.argv[1] not in checks:
        print(__doc__)
        sys.exit(2)
    sys.exit(checks[sys.argv[1]](sys.argv[2], sys.argv[3]))
