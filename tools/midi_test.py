#!/usr/bin/env python3
"""A tune and a SoundFont to play it with, for ci_render.sh, and what they
have to sound like.

  midi_test.py font <out.sf2>     a font whose instruments are all a sine
  midi_test.py damaged <dir> <n>  n damaged tunes, bad0.mid and on, and fonts,
                                  bad0/bad.sf2 and on
  midi_test.py heard <wav> [pure] whether the tune is what was recorded, and
                                  whether by the font

The tune is four seconds long and starts again: an A for one, nothing for
one, the A above it for one, at another tempo, and nothing for one.
"""
import cmath
import math
import os
import random
import struct
import sys

RATE = 44100


def tune():
    def track(*events):
        data = b""
        for ticks, event in events:
            length = [ticks & 127]
            while ticks > 127:
                ticks >>= 7
                length.append(ticks & 127 | 128)
            data += bytes(length[::-1]) + event
        data += b"\0\xff\x2f\0"
        return b"MTrk" + struct.pack(">I", len(data)) + data

    # 96 ticks a beat: half a second, and from the third second on, a quarter
    tempo = track((0, b"\xff\x51\x03\x07\xa1\x20"), (384, b"\xff\x51\x03\x03\xd0\x90"),
                  (767, b"\xff\x01\x03end"), (1, b"\xb1\x07\x64"))
    # (the second note's status is the first's, and velocity 0 ends one)
    notes = track((0, b"\xc0\x10"), (0, b"\x90\x45\x64"), (192, b"\x45\0"),
                  (192, b"\x51\x64"), (384, b"\x51\0"))
    return b"MThd" + struct.pack(">IHHH", 6, 1, 2, 96) + tempo + notes


def font():
    def chunk(name, data):
        return name + struct.pack("<I", len(data)) + data + b"\0" * (len(data) & 1)

    def text(s):
        return s.ljust(20, b"\0")

    def words(*w):
        return struct.pack("<%dH" % len(w), *w)

    cycle, frames = 100, 4000
    pcm = b"".join(struct.pack("<h", int(16000 * math.sin(2 * math.pi * i / cycle)))
                   for i in range(frames + 46))
    parts = (
        (b"phdr", text(b"tone") + words(0, 0, 0) + bytes(12) + text(b"kit") + words(0, 128, 1)
         + bytes(12) + text(b"EOP") + words(0, 0, 2) + bytes(12)),
        (b"pbag", words(0, 0, 1, 0, 2, 0)), (b"pmod", bytes(10)),
        (b"pgen", words(41, 0, 41, 0, 0, 0)),
        (b"inst", text(b"tone") + words(0) + text(b"EOI") + words(1)),
        (b"ibag", words(0, 0, 2, 0)), (b"imod", bytes(10)), (b"igen", words(54, 1, 53, 0, 0, 0)),
        (b"shdr", text(b"sine") + struct.pack("<5IBbHH", 0, frames, cycle, frames - cycle,
                                              44000, 69, 0, 0, 1) + text(b"EOS") + bytes(26)))
    return chunk(b"RIFF", b"sfbk"
                 + chunk(b"LIST", b"INFO" + chunk(b"ifil", words(2, 1)))
                 + chunk(b"LIST", b"sdta" + chunk(b"smpl", pcm))
                 + chunk(b"LIST", b"pdta" + b"".join(chunk(n, d) for n, d in parts)))


def damaged(out, count):
    rnd = random.Random(5)
    for i in range(count):
        for data, name in ((tune(), "bad%d.mid" % i), (font(), "bad%d/bad.sf2" % i)):
            data = bytearray(data)
            tail = max(data.find(b"pdta"), 0)
            for _ in range(rnd.choice((1, 4, 16))):
                data[rnd.randrange(tail, len(data))] = rnd.choice((0, 255, rnd.randrange(256)))
            if i % 5 == 4:
                del data[rnd.randrange(len(data)):]
            path = os.path.join(out, name)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            open(path, "wb").write(data)


def heard(path, pure):
    data = open(path, "rb").read()[44:]
    both = struct.unpack("<%dh" % (len(data) // 2), data[:len(data) // 2 * 2])
    mono = [a + b for a, b in zip(both[::2], both[1::2])]
    start = next((i for i, x in enumerate(mono) if abs(x) > 30), None)
    if start is None:
        return "nothing is heard"

    def part(second, hz):
        """How much of a pitch there is in the middle of a second"""
        at = start + int((second + 0.3) * RATE)
        n = RATE // 5 * 2
        turn = cmath.exp(-2j * math.pi * hz / RATE)
        total, phase = 0, 1
        for x in mono[at:at + n]:
            total += x * phase
            phase *= turn
        return 2 * abs(total) / n

    if len(mono) - start < 7 * RATE:
        return "too short"
    wrong = []
    for second in range(7):
        low, high = part(second, 440), part(second, 880)
        beside = max(part(second, hz * f) for hz in (440, 880) for f in (0.97, 1.03))
        print("second %d: 440 Hz %.0f, 880 Hz %.0f, beside them %.0f" % (second, low, high, beside))
        want = (low, high)[second % 4 // 2]
        if second % 2:
            good = max(low, high) < 60
        else:
            # (the core's organ has overtones, the font's sine none)
            good = want > 800 and beside < want / 10 \
                and (low < want / 10 if second % 4 else (high < want / 50) == pure)
        if not good:
            wrong.append(second)
    return "wrong in seconds %s" % wrong if wrong else 0


if __name__ == "__main__":
    if sys.argv[1] == "font":
        open(sys.argv[2], "wb").write(font())
    elif sys.argv[1] == "damaged":
        damaged(sys.argv[2], int(sys.argv[3]))
    else:
        sys.exit(heard(sys.argv[2], sys.argv[3:] == ["pure"]))
