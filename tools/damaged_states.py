#!/usr/bin/env python3
"""damaged_states.py: a save state, damaged, for the core to refuse.

  damaged_states.py <state> <count> <prefix> [seed]

Writes <prefix>000 and on.  Every other one has its sum put right again
(State_Sum in common/savestate.c), so that what is wrong with it is found
by the part that reads it and not at the door.
"""
import random
import struct
import sys

HEADER = 20		# words
SUMMED_FROM = 4		# words


def seal(b, used):
    a, s = 1, 0
    for v in struct.unpack("<%dI" % (used // 4 - SUMMED_FROM),
                           bytes(b[SUMMED_FROM * 4:used])):
        a = (a + v) & 0xffffffff
        s = (s + a) & 0xffffffff
    b[12:16] = struct.pack("<I", a ^ (((s << 7) | (s >> 25)) & 0xffffffff))


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        return 2
    data = open(sys.argv[1], "rb").read()
    rnd = random.Random(int(sys.argv[4]) if len(sys.argv) > 4 else 99)
    used = struct.unpack("<i", data[8:12])[0]
    same = bytearray(data)
    seal(same, used)
    if bytes(same) != data:
        print("the sum here is not the core's")
        return 1
    for i in range(int(sys.argv[2])):
        b = bytearray(data)
        kind = i // 2 % 5
        if kind == 0:		# the header and the names
            o = rnd.randrange(16, (HEADER + 40) * 4) & ~3
            b[o:o + 4] = struct.pack("<i", rnd.choice(
                [-1, 0, 1, 3, 0x7fffffff, -0x80000000, 65536]))
        elif kind == 1:		# numbers set to extremes
            for _ in range(rnd.randint(1, 8)):
                o = rnd.randrange(HEADER * 4, used - 4) & ~3
                b[o:o + 4] = struct.pack("<i", rnd.choice(
                    [-1, -2, 0x7fffffff, -0x80000000, 0x7f800000,
                     0x7fc00000, 65536, 5]))
        elif kind == 2:		# bytes
            for _ in range(rnd.randint(1, 200)):
                b[rnd.randrange(HEADER * 4, used)] = rnd.randrange(256)
        elif kind == 3:		# a piece left out
            o = rnd.randrange(HEADER * 4, used - 64) & ~3
            n = rnd.randrange(4, 4096) & ~3
            b[o:used - n] = data[o + n:used]
        else:			# cut short
            n = rnd.randrange(HEADER * 4, used) & ~3
            b[8:12] = struct.pack("<i", n)
        if i & 1:
            seal(b, min(max(struct.unpack("<i", b[8:12])[0], 16), used))
        open("%s%03d" % (sys.argv[3], i), "wb").write(bytes(b))
    return 0


if __name__ == "__main__":
    sys.exit(main())
