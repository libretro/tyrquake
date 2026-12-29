#!/usr/bin/env python3
"""sound_is.py A.wav TONE:SECONDS...: which of the test game's tones is heard,
and for how long, one after the other (- is silence, + more than one at once)?

For tools/ci_render.sh.  The tones are the square waves that
tools/halflife_disc.py makes, in Hz, at any pitch.  SECONDS may be left out
(some of it), and what comes before the first and after the last tone is not
looked at.  A tone may be 4 in a hundred off, a time 0.15 seconds."""
import struct
import sys
import wave

w = wave.open(sys.argv[1])
rate, ways = w.getframerate(), w.getnchannels()
data = w.readframes(w.getnframes())
left = struct.unpack('<%dh' % (len(data) // 2), data)[::ways]
part = rate // 20
heard = []
for at in range(0, len(left) - part, part):
    s = left[at:at + part]
    if max(map(abs, s)) < 60:
        heard.append(0)
        continue
    # from one rise to the next, all of them alike or not
    rises = [i for i in range(1, part) if s[i - 1] < 0 <= s[i]]
    gaps = [b - a for a, b in zip(rises, rises[1:])]
    if len(gaps) < 2 or max(gaps) - min(gaps) > 3 + max(gaps) // 20:
        heard.append(-1)
    else:
        heard.append(rate * len(gaps) / (rises[-1] - rises[0]))


def like(a, b):
    return a == b if a <= 0 or b <= 0 else abs(a - b) <= 0.04 * b


runs = []
for tone in heard:
    if runs and like(tone, runs[-1][0]):
        runs[-1][1] += 0.05
    else:
        runs.append([tone, 0.05])
# (a piece with the end of one and the start of another is neither)
kept = []
for tone, long in runs:
    if long < 0.11 and tone:
        if kept:
            kept[-1][1] += long
    elif kept and like(tone, kept[-1][0]):
        kept[-1][1] += long
    else:
        kept.append([tone, long])
if kept and not kept[0][0]:
    kept.pop(0)
if len(kept) > 1 and not kept[-1][0]:
    kept.pop()
want = []
for arg in sys.argv[2:]:
    tone, _, long = arg.partition(':')
    want.append(({'-': 0, '+': -1}.get(tone) if tone in '-+' else float(tone),
                 float(long) if long else None))
print('heard:', ' '.join('%s:%.2f' % ({0: '-', -1: '+'}.get(t, '%.0f' % t), n) for t, n in kept))
if len(kept) != len(want) or any(not like(t, u) or (n is not None and abs(m - n) > 0.15)
                                 for (t, m), (u, n) in zip(kept, want)):
    sys.exit('sound_is: not what was asked for')
