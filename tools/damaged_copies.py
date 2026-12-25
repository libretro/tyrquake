#!/usr/bin/env python3
"""damaged_copies.py <file> <count> <out dir> <name> [first last]: a file
damaged in as many ways, as <out dir>/NNN/<name>: cut short, bytes changed,
numbers set to extremes, stretches overwritten; what is changed lies from
first to last.  The same each time.
"""
import os
import random
import struct
import sys


def main():
    path, count, out, name = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
    data = open(path, "rb").read()
    first = int(sys.argv[5]) if len(sys.argv) > 5 else 0
    last = min(int(sys.argv[6]) if len(sys.argv) > 6 else len(data), len(data)) - 4
    rnd = random.Random(99)
    for k in range(count):
        b = bytearray(data)
        kind = k % 5
        if kind == 0:
            b = b[:rnd.randrange(first, last)]
        elif kind == 1:
            for _ in range(rnd.randint(1, 8)):
                b[rnd.randrange(first, last)] = rnd.randrange(256)
        elif kind == 2:
            o = rnd.randrange(first, last) & ~3
            b[o:o + 4] = struct.pack("<I", rnd.choice(
                [0xffffffff, 0x7fffffff, 0x80000000, 0, 0x40000000, len(b)]))
        elif kind == 3:
            for _ in range(rnd.randint(20, 200)):
                b[rnd.randrange(first, last)] ^= 1 << rnd.randrange(8)
        else:
            o = rnd.randrange(first, last)
            n = min(rnd.randint(4, 64), last - o)
            b[o:o + n] = rnd.randbytes(n)
        d = os.path.join(out, "%03d" % k, os.path.dirname(name))
        os.makedirs(d, exist_ok=True)
        open(os.path.join(out, "%03d" % k, name), "wb").write(b)


main()
