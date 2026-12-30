#!/usr/bin/env python3
"""rings_check.py A.wav LEAST MOST [LATER]: a sound of the test game's ends:
is what is left of it in the room, a tenth of a second later, between so many
dB below it (999: any less, none too)?  And half a second after that it has
gone down by LATER more, at least."""
import math
import struct
import sys
import wave

w = wave.open(sys.argv[1])
rate, ways = w.getframerate(), w.getnchannels()
data = w.readframes(w.getnframes())
left = struct.unpack('<%dh' % (len(data) // 2), data)[::ways]
part = rate // 50
loud = [math.sqrt(sum(v * v for v in left[i:i + part]) / float(part))
        for i in range(0, len(left) - part, part)]
top = max(loud)
end = max(i for i, v in enumerate(loud) if v > top * 0.7)
def below(at):
    v = sum(loud[at:at + 3]) / 3
    return 20 * math.log10(top / v) if v > 1 else 999
first, then = below(end + 5), below(end + 30)
print('%.0f dB below it, then %.0f' % (first, then))
sys.exit(not (float(sys.argv[2]) <= first <= float(sys.argv[3])
              and (len(sys.argv) < 5 or then >= first + float(sys.argv[4]))))
