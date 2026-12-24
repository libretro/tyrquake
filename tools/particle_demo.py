#!/usr/bin/env python3
"""particle_demo.py <pak> <out.dem>: demo1 with a pile of particles added
wherever something explodes in it, so that many of them, equally far away,
are at the same pixels."""
import struct, sys

pak = open(sys.argv[1], 'rb').read()
at, size = struct.unpack_from('<ii', pak, 4)
demo = None
for i in range(size // 64):
    name, off, n = struct.unpack_from('<56sii', pak, at + i * 64)
    if name.split(b'\0')[0] == b'demo1.dem':
        demo = pak[off:off + n]
if demo is None:
    sys.exit('particle_demo: no demo1.dem')
pos = demo.index(b'\n') + 1                     # (the CD track)
out, added = [demo[:pos]], 0
while pos + 16 <= len(demo):
    n = struct.unpack_from('<i', demo, pos)[0]
    block = demo[pos:pos + 16 + n]
    pos += 16 + n
    out.append(block)
    hit = block.find(b'\x17\x03', 16)           # svc_temp_entity, TE_EXPLOSION
    if hit < 0 or hit + 8 > len(block):
        continue
    # TE_TAREXPLOSION: 1024 particles within 16 units of the place
    more = (b'\x17\x04' + block[hit + 2:hit + 8]) * 2
    out.append(struct.pack('<i', len(more)) + block[4:16] + more)
    added += 1
if not added:
    sys.exit('particle_demo: nothing explodes')
open(sys.argv[2], 'wb').write(b''.join(out))
print('%d piles' % added)
