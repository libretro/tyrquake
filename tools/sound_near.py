#!/usr/bin/env python3
"""sound_near.py A.wav B.wav: the same sounds at the same times?

For tools/ci_render.sh: a core for a small heap resamples a sound more
simply than the others do (sndk_window in common/snd_kernel.h).  What is
left of one with the other taken from it has to be a small part of it, over
the whole."""
import array
import struct
import sys

MOST = 0.25          # of its loudness, over the whole


def load(path):
    data = open(path, 'rb').read()
    at, kind, rate = 12, None, 0
    while at + 8 <= len(data):
        name, size = data[at:at + 4], struct.unpack('<I', data[at + 4:at + 8])[0]
        if name == b'fmt ':
            kind, _, rate = struct.unpack('<HHI', data[at + 8:at + 16])
            bits = struct.unpack('<H', data[at + 22:at + 24])[0]
        elif name == b'data':
            body = data[at + 8:at + 8 + size]
            samples = array.array('f' if bits == 32 else 'h')
            samples.frombytes(body[:len(body) // samples.itemsize * samples.itemsize])
            if sys.byteorder == 'big':
                samples.byteswap()
            return samples, rate
        at += 8 + size + (size & 1)
    sys.exit('sound_near: %s has no samples' % path)


def power(s):
    return sum(float(x) * x for x in s)


a, rate = load(sys.argv[1])
b, other = load(sys.argv[2])
if len(a) != len(b) or rate != other or not len(a):
    sys.exit('sound_near: %d samples and %d' % (len(a), len(b)))
whole = power(a)
off = power(float(x) - y for x, y in zip(a, b))
part = (off / whole) ** 0.5 if whole else 1.0
print('sound_near: %.3f of it is not the same' % part)
sys.exit(part > MOST)
