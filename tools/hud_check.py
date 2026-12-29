#!/usr/bin/env python3
"""hud_check.py <without.ppm> <with.ppm> [plain|blue]: the same frame of the
tests' game without and with what "test_show" tells (halflife_game.c), whose
pictures are plain blocks (halflife_level.py).  blue: as Blue Shift has them.  Each must be where it goes, in
its colour, and nothing elsewhere.  plain: without the pictures there are
letters instead."""
import sys


def frame(name):
    d = open(name, "rb").read().split(b"\n", 3)
    w, h = map(int, d[1].split())
    return w, h, d[3]


W, H, a = frame(sys.argv[1])
if frame(sys.argv[2])[:2] != (W, H):
    sys.exit("hud_check: two sizes")
b = frame(sys.argv[2])[2]
k = 2 if W >= 640 else 1                # the pictures for 640 are twice the size
changed = set()
for y in range(H):
    for x in range(W):
        i = (y * W + x) * 3
        if max(abs(a[i + c] - b[i + c]) for c in range(3)) > 12:
            changed.add((x, y))


def lit(x, y, w, h):
    return [(u, v) for v in range(y, y + h) for u in range(x, x + w)]


if sys.argv[3:] == ["plain"]:
    low = [p for p in changed if p[1] > H - 20 * k]
    print("%d pixels changed at the bottom" % len(low))
    sys.exit(not 100 < len(low) < 4000)

w, h = W // k, H // k
base = h - 15                           # figures are 6 by 10
want = {}


def block(what, x, y, bw, bh, colour=None, part=1.0):
    want[what] = (x * k, y * k, bw * k, bh * k, colour, part)


def figure(what, x, y, digit):
    block("%s %d" % (what, digit), x, y, 6, digit + 1)


YELLOW, RED, GREEN, BLUE = (1, 1, 0), (1, 0, 0), (0, 1, 0), (0, 0, 1)
if sys.argv[3:] == ["blue"]:
    YELLOW = BLUE
block("cross", 6, base - 1, 12, 12, YELLOW)
figure("health", 21, base, 7)
figure("health", 27, base, 3)
block("divider", 36, base - 1, 1, 12)
block("suit", w // 5, base - 5, 10, 20)
figure("suit", w // 5 + 16, base, 5)
figure("suit", w // 5 + 22, base, 0)
x = w - 24 - 8
figure("clip", x - 18, base, 3)
figure("clip", x - 12, base, 0)
want["bar"] = ((x - 3) * k, base * k, 1, 10 * k, None, 1.0)
figure("ammo", x + 6, base, 4)
figure("ammo", x + 12, base, 5)
block("ammo's picture", x + 18, base - 1, 8, 8, YELLOW)
block("lamp", w - 24, 5, 16, 8, YELLOW)
block("its beam", w - 8, 5, 4, 8, YELLOW)
block("harm", 2, h - 32, 16, 16)
block("pain in front", w // 2 - 8, h // 2 - 24, 16, 8, RED)
want["weapon picked up"] = (W - 30 * k - 10, H - (75 if k == 1 else 135), 30 * k, 10 * k, None, 1.0)
want["train"] = (W // 3 + 3 * k, H - 22 * k, 12 * k, 12 * k, YELLOW, 1.0)
block("aim", w // 2 - 4, h // 2 - 4, 8, 8, GREEN, 0.7)
want["title"] = (W // 4, H // 2, 64, 18, BLUE, 0.2)

bad, seen = [], set()
for what, (x, y, bw, bh, colour, part) in want.items():
    area = lit(x, y, bw, bh)
    n = sum(p in changed for p in area)
    # one pixel round for how the renderers round
    seen.update(lit(x - 1, y - 1, bw + 2, bh + 2))
    if n < 0.85 * part * len(area):
        bad.append("%s: %d of %d" % (what, n, len(area)))
    elif colour:
        d = [sum(b[(v * W + u) * 3 + c] - a[(v * W + u) * 3 + c] for u, v in area
                 if (u, v) in changed) for c in range(3)]
        least = min(d[c] for c in range(3) if colour[c])
        most = max(d[c] for c in range(3) if not colour[c]) if 0 in colour else 0
        if least <= most:
            bad.append("%s: %s" % (what, d))
# The lamp is lit twice, its charge over its body, and its beam once
def light(what):
    x, y, bw, bh = want[what][:4]
    area = lit(x, y, bw, bh)
    return sum(b[(v * W + u) * 3 + 1] - a[(v * W + u) * 3 + 1] for u, v in area) / len(area)


if light("lamp") < 1.3 * light("its beam"):
    bad.append("the lamp's light: %.0f, its beam's %.0f" % (light("lamp"), light("its beam")))
stray = [p for p in changed if p not in seen]
if len(stray) > 40:
    bad.append("%d pixels elsewhere, at %s" % (len(stray), sorted(stray)[:3]))
print("; ".join(bad) or "all there")
sys.exit(bool(bad))
