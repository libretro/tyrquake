#!/usr/bin/env python3
"""How a renderer lights models.

  model_light.py lit <pak> <out.lit>
      coloured light for e1m1: its own, ten parts red to four blue
  model_light.py phong <plain.ppm> <phong.ppm> [<another renderer's>]
      r_phongshading must show, and look the same in both renderers
  model_light.py tint <white.ppm> <coloured.ppm>
      the weapon, bottom centre above the status bar, must turn redder"""
import struct, sys

def frame(name):
    head = open(name, 'rb').read().split(b'\n', 3)
    w, h = (int(v) for v in head[1].split())
    return w, h, head[3]

def apart(a, b, least):
    return sum(max(abs(a[i + c] - b[i + c]) for c in range(3)) > least
               for i in range(0, min(len(a), len(b)), 3) if a[i:i + 3] != b[i:i + 3])

if sys.argv[1] == 'lit':
    pak = open(sys.argv[2], 'rb').read()
    at, size = struct.unpack_from('<ii', pak, 4)
    for i in range(size // 64):
        name, off, n = struct.unpack_from('<56sii', pak, at + i * 64)
        if name.split(b'\0')[0] == b'maps/e1m1.bsp':
            first, count = struct.unpack_from('<ii', pak, off + 4 + 8 * 8)
            light = pak[off + first:off + first + count]
            rgb = bytearray(count * 3)
            rgb[0::3] = light
            rgb[1::3] = bytes(v * 7 // 10 for v in light)
            rgb[2::3] = bytes(v * 4 // 10 for v in light)
            open(sys.argv[3], 'wb').write(b'QLIT' + struct.pack('<i', 1) + rgb)
            sys.exit(0)
    sys.exit('model_light: no e1m1')
if sys.argv[1] == 'phong':
    w, h, plain = frame(sys.argv[2])
    phong = frame(sys.argv[3])[2]
    n = apart(plain, phong, 4)
    print('%d pixels lit another way' % n)
    if n * 200 < w * h:
        sys.exit('model_light: r_phongshading does not show')
    if len(sys.argv) > 4:
        n = apart(phong, frame(sys.argv[4])[2], 24)
        print('%d pixels apart' % n)
        if n * 2000 > w * h:
            sys.exit('model_light: the renderers do not agree')
else:
    share = []
    for name in sys.argv[2:4]:
        w, h, px = frame(name)
        red = blue = 0
        for y in range(h * 70 // 100, h * 78 // 100):
            for x in range(w * 49 // 100, w * 51 // 100):
                red  += px[(y * w + x) * 3]
                blue += px[(y * w + x) * 3 + 2]
        share.append(red / float(max(blue, 1)))
    print('red to blue %.2f, then %.2f' % tuple(share))
    if share[1] < share[0] * 1.5:
        sys.exit('model_light: the weapon does not take the colour of the light')
