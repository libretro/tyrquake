#!/usr/bin/env python3
"""halflife_level.py <pak0.pak> <out dir>: a level of Quake's as Half-Life
would have it, for a core to draw the same.

  <out>/quake/id1/pak1.pak   maps/hltest.bsp, BSP version 29
  <out>/hl/valve/pak0.pak    the same level, BSP version 30: every texture
                             with a shuffled palette of its own, every other
                             one in a WAD3 archive, liquids named '!', light
                             in red, green and blue, and beside it what a
                             Half-Life directory has that must not be taken
                             for Quake's (gfx.wad, a palette, settings)
  <out>/hl/valve/maps/hltest.bsp  to start the core with
  <out>/game/maps/hltest1.bsp, hltest2.bsp  the same with what
                             tools/halflife_game.c plays: a clock, and in the
                             first a trigger that leads to the second; and
                             hltest3.bsp, from under a sky (gfx/env), with track 2
                             hltest5.bsp, whose door and gate are a belt
  <out>/game/sprites, titles.txt, decals.wad  numbers, a weapon and a title
                             of ours, for tools/hud_check.py: every part a
                             plain block; and a mark for walls
  <out>/level.pak            the level and its archive, for damaged_files.py

pak0.pak is linked into both.  Both have the textures without the colours
that ignore light, a sky of one colour, a door whose texture has holes, and
of the entities only those that are part of the level: the hulls differ,
and so where a monster stands.
"""
import os
import random
import re
import struct
import sys

LUMPS = 15
ENT, PLANES, TEX, VERT, VIS, NODES, TEXINFO, FACES, LIGHT = range(9)
EDGES, SURFEDGES, MODELS = 12, 13, 14
FENCE = b"{hltest"
BELT = b"scroll1"


def read_pack(path):
    src = open(path, "rb").read()
    dirofs, dirlen = struct.unpack("<ii", src[4:12])
    files = {}
    for i in range(dirlen // 64):
        e = src[dirofs + i * 64:dirofs + (i + 1) * 64]
        pos, length = struct.unpack("<ii", e[56:64])
        files[e[:56].split(b"\0")[0].decode()] = src[pos:pos + length]
    return files


def write_pack(path, files):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    body, table = b"", b""
    for name, data in files:
        table += name.encode().ljust(56, b"\0")
        table += struct.pack("<ii", 12 + len(body), len(data))
        body += data + b"\0" * (-len(data) % 4)
    with open(path, "wb") as f:
        f.write(b"PACK" + struct.pack("<ii", 12 + len(body), len(table)) + body + table)


def write_bsp(version, lumps):
    ofs, head, body = 4 + LUMPS * 8, b"", b""
    for l in lumps:
        head += struct.pack("<ii", ofs + len(body), len(l))
        body += l + b"\0" * (-len(l) % 4)
    return struct.pack("<i", version) + head + body


def canonical(pal):
    """Each colour as the nearest of those that light acts on."""
    out = []
    for i in range(256):
        c = pal[i * 3:i * 3 + 3]
        out.append(min(range(224), key=lambda k: (sum(
            (a - b) ** 2 for a, b in zip(pal[k * 3:k * 3 + 3], c)), k)))
    return out


def textures(lump, to):
    """[name, width, height, picture by level], or None where there is none"""
    out = []
    n = struct.unpack("<i", lump[:4])[0]
    for ofs in struct.unpack("<%di" % n, lump[4:4 + 4 * n]):
        if ofs < 0:
            out.append(None)
            continue
        name, w, h = struct.unpack("<16sII", lump[ofs:ofs + 24])
        name = name.split(b"\0")[0]
        mips = []
        for k, o in enumerate(struct.unpack("<4I", lump[ofs + 24:ofs + 40])):
            size = (w >> k) * (h >> k)
            mips.append(bytes(lump[ofs + o:ofs + o + size]).translate(bytes(to)))
        out.append([name, w, h, mips])
    return out


def miptex(name, w, h, mips, tail=b"", outside=False):
    ofs, at = [], 40
    for m in mips:
        ofs.append(0 if outside else at)
        at += len(m)
    head = struct.pack("<16sII4I", name, w, h, *ofs)
    return head if outside else head + b"".join(mips) + tail


def texture_lump(entries):
    n = len(entries)
    at, table, body = 4 + 4 * n, b"", b""
    for e in entries:
        if e is None:
            table += struct.pack("<i", -1)
            continue
        table += struct.pack("<i", at + len(body))
        body += e + b"\0" * (-len(e) % 4)
    return struct.pack("<i", n) + table + body


def with_palette(tex, pal, rnd):
    """The picture with its colours numbered another way, and the list"""
    name, w, h, mips = tex
    to = list(range(255))
    rnd.shuffle(to)
    to.append(255)                      # the hole keeps its number
    if name[:1] == b"!":                # two of a liquid's are none of its picture
        free = [c for c in range(255) if not any(c in m for m in mips)][:2]
        for c, at in zip(free, (3, 4)):
            other = to.index(at)
            to[c], to[other] = at, to[c]
    mine = bytearray(768)
    for c in range(256):
        mine[to[c] * 3:to[c] * 3 + 3] = pal[c * 3:c * 3 + 3]
    if name[:1] == b"{":
        mine[765:768] = b"\0\0\xff"
    if name[:1] == b"!" and len(free) == 2:     # what it is like to be in it
        mine[9:13] = bytes((8, 24, 250, 200))
    mips = [m.translate(bytes(to)) for m in mips]
    return miptex(name, w, h, mips, struct.pack("<H", 256) + bytes(mine) + b"\0\0")


def wad3(items):
    body, table = b"", b""
    for name, data in items:
        table += struct.pack("<iiibbbb16s", 12 + len(body), len(data), len(data),
                             0x43, 0, 0, 0, name.upper())
        body += data + b"\0" * (-len(data) % 4)
    return b"WAD3" + struct.pack("<ii", len(items), 12 + len(body)) + body + table


def sprite(frames, kind=1, pal=None):
    """Pictures as Half-Life's sprites are, of (width, height, bytes)"""
    pal = pal or bytes(v for c in range(256) for v in (c, c, c))
    w, h = frames[0][:2]
    out = b"IDSP" + struct.pack("<iiifiiifi", 2, 2, kind, 1.0, w, h, len(frames), 0, 0)
    out += struct.pack("<H", 256) + pal
    for w, h, px in frames:
        out += struct.pack("<iiiii", 0, -w // 2, h // 2, w, h) + px
    return out


def letters():
    """gfx.wad with Half-Life's two sorts of letters: blocks, each with a
    column to the left of it and one to the right that are empty
    (font_check.py)"""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from font_check import letter
    items = []
    for name, big, high, rows in ((b"conchars", False, 12, 128), (b"creditsfont", True, 19, 114)):
        px = bytearray((b"\0" if big else b"\xff") * (256 * rows))
        table, x, y = b"", 0, 0
        for c in range(256):
            w, first, last = letter(c, big) if 32 <= c < 128 else (0, 0, 0)
            if x + w > 256:
                x, y = 0, y + high
            table += struct.pack("<Hh", y * 256 + x, w)
            for r in range(first, last) if c > 32 else ():
                px[(y + r) * 256 + x + 1:(y + r) * 256 + x + w - 1] = b"\xfe" * (w - 2)
            x += w
        pal = bytes(v for c in range(256) for v in (c, c, c))
        items.append((name, struct.pack("<iiii", 256, rows, 0, high) + table + bytes(px)
                      + struct.pack("<H", 256) + pal + b"\0\0"))
    return wad3(items)


def hud(out):
    """What is on the screen: in the sprite "blocks" the left half is light,
    the right half is half as bright.  Figure n is n + 1 rows of light."""
    os.makedirs(out + "/sprites", exist_ok=True)
    parts, arts = "", ""
    for size, k in ((320, 1), (640, 2)):
        w, h = 256, 64
        px = bytearray(b"\xff" * 128 + b"\x80" * 128) * h
        parts += "".join("%s %d blocks %d 0 %d %d\n" % (n, size, s, a * k, b * k) for n, s, a, b in (
            ("selection", 128, 40, 10), ("cross", 0, 12, 12), ("suit_full", 0, 10, 20),
            ("suit_empty", 128, 10, 20), ("flash_full", 0, 16, 8), ("flash_empty", 128, 16, 8),
            ("flash_beam", 0, 4, 8), ("divider", 0, 1, 12), ("dmg_heat", 0, 16, 16)))
        parts += "".join("bucket%d %d blocks 0 0 %d %d\n" % (n, size, 6 * k, 6 * k) for n in range(6))
        parts += "".join("number_%d %d figures%d %d 0 %d %d\n" % (n, size, size, n * 6 * k, 6 * k, 10 * k)
                         for n in range(10))
        arts += "weapon %d blocks 0 0 %d %d\n" % (size, 30 * k, 10 * k)
        arts += "weapon_s %d blocks 0 0 %d %d\n" % (size, 30 * k, 10 * k)
        arts += "ammo %d blocks 0 0 %d %d\n" % (size, 8 * k, 8 * k)
        arts += "crosshair %d aim 0 0 %d %d\n" % (size, 8 * k, 8 * k)
        fig = bytes(255 if y // k <= x // (6 * k) else 0
                    for y in range(10 * k) for x in range(60 * k))
        open(out + "/sprites/figures%d.spr" % size, "wb").write(sprite([(60 * k, 10 * k, fig)]))
        red = bytes(v for c in range(256) for v in (c, 0, 0))
        side = [(16 * k, 8 * k, b"\xff" * (128 * k * k)), (8 * k, 16 * k, b"\xff" * (128 * k * k))]
        open(out + "/sprites/%d_pain.spr" % size, "wb").write(sprite(side * 2, pal=red))
        open(out + "/sprites/%d_train.spr" % size, "wb").write(
            sprite([(12 * k, 12 * k, bytes([c]) * (144 * k * k)) for c in (64, 255)]))
    open(out + "/sprites/blocks.spr", "wb").write(sprite([(w, h, bytes(px))]))
    # a green square with a hole in the middle
    aim = bytes(255 if 4 <= x < 12 and 4 <= y < 12 else 1 for y in range(16) for x in range(16))
    green = b"\0\0\0" + b"\0\xff\0" * 255
    open(out + "/sprites/aim.spr", "wb").write(sprite([(16, 16, aim)], 3, green))
    # what a beam is of: light down its middle, dark at its sides
    beam = bytes(255 - abs(x * 2 - 15) * 16 for y in range(16) for x in range(16))
    open(out + "/sprites/beam.spr", "wb").write(sprite([(16, 16, beam)]))
    # smoke: how much of white, none at all in its corners
    round_ = bytes(max(0, 255 - ((2 * x - 31) ** 2 + (2 * y - 31) ** 2) // 4)
                   for y in range(32) for x in range(32))
    open(out + "/sprites/smoke.spr", "wb").write(sprite([(32, 32, round_)], 2))
    open(out + "/sprites/muzzleflash1.spr", "wb").write(sprite([(32, 32, round_)]))
    open(out + "/sprites/hud.txt", "w").write("%d\n%s" % (parts.count("\n"), parts))
    open(out + "/sprites/weapon_test.txt", "w").write("%d // two sizes\n%s" % (arts.count("\n"), arts))
    # what can be left on a wall: the second is a red square, all but its edge
    def mark(name, c, px):
        pal = b"\xff" * 765 + c
        return name, miptex(name, 64, 64, [px, px[:1024], px[:256], px[:64]],
                            struct.pack("<H", 256) + pal + b"\0\0")
    px = bytes(255 if 4 <= x < 60 and 4 <= y < 60 else 0 for y in range(64) for x in range(64))
    open(out + "/decals.wad", "wb").write(wad3([mark(b"{other", b"\0\0\xff", px),
                                                mark(b"{mark", b"\xff\x10\x10", px)]))
    open(out + "/letters.wad", "wb").write(letters())
    open(out + "/titles.txt", "w").write(
        "$position 0.25 0.5\r\n$effect 0\r\n$color 40 80 250\r\n$color2 0 0 0\r\n"
        "$fadein 0.1\r\n$holdtime 9\r\n$fadeout 1\r\n\r\n"
        "TESTTITLE\r\n{\r\nMMMMMMMM\r\nMMMM\r\n}\r\n")


def sky_box(out):
    """A box whose sides have a colour for each quarter (sky_check.py)"""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from sky_check import colour
    os.makedirs(out + "/gfx/env", exist_ok=True)
    for i, side in enumerate(("rt", "lf", "bk", "ft", "up", "dn")):
        rows = b""
        for y in range(63, -1, -1):     # (from the lowest up)
            for x in range(64):
                r, g, b = colour(i, x >= 32, y >= 32)
                rows += bytes((b, g, r))
        if side == "bk":                # one as it also may be
            pal = b"".join(bytes(colour(i, n & 1, n & 2)[::-1]) + b"\0" for n in range(4))
            data = b"BM" + struct.pack("<IIIIiiHHIIiiII", 1078 + 4096, 0, 1078, 40, 64, 64, 1, 8,
                                       0, 4096, 0, 0, 0, 0) + pal + b"\0" * (1024 - len(pal))
            data += b"".join(bytes((x >= 32) + 2 * (y >= 32) for x in range(64))
                             for y in range(63, -1, -1))
            open("%s/gfx/env/test%s.bmp" % (out, side), "wb").write(data)
        else:
            open("%s/gfx/env/test%s.tga" % (out, side), "wb").write(
                bytes((0, 0, 2)) + b"\0" * 9 + struct.pack("<HHBB", 64, 64, 24, 0) + rows)


TANK = 50                   # one of e1m1's models, a trigger of 54 x 30 x 62
SIGN = 55                   # and another, and one that is flat
SLAB = 48


def move_model(lumps, faces, model, by):
    """One of a level's models, in another place: its faces, points and planes,
    and a box as large as it is (Quake's are one smaller, Half-Life's are not)"""
    planes, points = bytearray(lumps[PLANES]), bytearray(lumps[VERT])
    at = model * 64
    box = struct.unpack("<6f", lumps[MODELS][at:at + 24])
    first, count = struct.unpack("<ii", lumps[MODELS][at + 56:at + 64])
    lumps[MODELS] = (lumps[MODELS][:at] + struct.pack("<6f", *(
                         v + by[i % 3] + (1 if i > 2 else -1) for i, v in enumerate(box)))
                     + lumps[MODELS][at + 24:])
    moved = set()
    for f in range(first, first + count):
        plane, side, edge, edges = struct.unpack("<HHiH", faces[f * 20:f * 20 + 10])
        for e in range(edge, edge + edges):
            n = struct.unpack("<i", lumps[SURFEDGES][e * 4:e * 4 + 4])[0]
            moved.update(struct.unpack("<HH", lumps[EDGES][abs(n) * 4:abs(n) * 4 + 4]))
        p = list(struct.unpack("<4fi", planes[plane * 20:plane * 20 + 20]))
        p[3] += sum(p[i] * by[i] for i in range(3))
        new = struct.pack("<4fi", *p)
        # (a plane that is there already is that one)
        for plane in range(len(planes) // 20):
            q = struct.unpack("<4f", planes[plane * 20:plane * 20 + 16])
            if max(abs(a - b) for a, b in zip(p, q)) < 0.001:
                break
        else:
            plane = len(planes) // 20
            planes += new
        faces[f * 20:f * 20 + 2] = struct.pack("<H", plane)
    for v in moved:
        p = struct.unpack("<3f", points[v * 12:v * 12 + 12])
        points[v * 12:v * 12 + 12] = struct.pack("<3f", *(a + b for a, b in zip(p, by)))
    lumps[PLANES], lumps[VERT] = bytes(planes), bytes(points)


def main():
    files = read_pack(sys.argv[1])
    out = sys.argv[2]
    rnd = random.Random(30)
    pal = files["gfx/palette.lmp"]
    to = canonical(pal)
    src = files["maps/e1m1.bsp"]
    lumps = []
    for i in range(LUMPS):
        o, n = struct.unpack("<ii", src[4 + i * 8:12 + i * 8])
        lumps.append(src[o:o + n])

    # the entities that are part of the level
    ents = lumps[ENT].split(b"\0")[0].decode("latin-1")
    keep = [e for e in re.findall(r"\{[^{}]*\}", ents) if re.search(
        r'"classname" "(worldspawn|info_player|func_(door|wall|button|plat|illusionary)"|light)', e)]

    # a door with holes: its faces get texture places of their own
    texs = textures(lumps[TEX], to)
    pic = bytearray(64 * 64)
    for y in range(64):
        for x in range(64):
            pic[y * 64 + x] = 255 if x % 16 < 11 and y % 16 < 11 else to[20 + (x + y) % 12]
    mips = [bytes(pic[((y << k) + (1 << k >> 1)) * 64 + (x << k) + (1 << k >> 1)]
                  for y in range(64 >> k) for x in range(64 >> k)) for k in range(4)]
    texs.append([FENCE, 64, 64, mips])
    info, faces = bytearray(lumps[TEXINFO]), bytearray(lumps[FACES])
    door = next(e for e in keep if '"func_door"' in e)
    model = int(re.search(r'"model" "\*(\d+)"', door).group(1))
    first, count = struct.unpack("<ii", lumps[MODELS][model * 64 + 56:model * 64 + 64])
    for f in range(first, first + count):
        t = struct.unpack("<h", faces[f * 20 + 10:f * 20 + 12])[0]
        faces[f * 20 + 10:f * 20 + 12] = struct.pack("<h", len(info) // 40)
        info += info[t * 40:t * 40 + 32] + struct.pack("<ii", len(texs) - 1, 0)
    lumps[TEXINFO] = bytes(info)
    print("door *%d of %d faces: %s" % (model, count, " ".join(
        "%g" % v for v in struct.unpack("<6f", lumps[MODELS][model * 64:model * 64 + 24]))))

    sky = to[245]
    plain, theirs, archive, sea = [], [], [], []
    # colours that Quake's palette has none of
    pale = bytes(min(255, v * m // 100 + 22) for i in range(0, 768, 3)
                 for v, m in zip([max(pal[i:i + 3])] * 3, (30 + i % 40, 78, 70 + i % 30)))
    for i, t in enumerate(texs):
        if t is None:
            plain.append(None)
            theirs.append(None)
            sea.append(None)
            continue
        name, w, h, mips = t
        if name.startswith(b"sky"):
            row = b"\0" * 128 + bytes([sky]) * 128
            plain.append(miptex(name, 256, 128, [
                (b"\0" * (128 >> k) + bytes([sky]) * (128 >> k)) * (128 >> k) for k in range(4)]))
            assert len(row) == 256
            t = [b"sky", 16, 16, [bytes([sky]) * (256 >> 2 * k) for k in range(4)]]
        else:
            plain.append(miptex(name, w, h, mips))
            if name[:1] == b"*":
                t = [b"!" + name[1:], w, h, mips]
        whole = with_palette(t, pal, rnd)
        sea.append(with_palette(t, pale, random.Random(i)))
        if i & 1:
            archive.append((t[0], whole))
            theirs.append(miptex(t[0], t[1], t[2], t[3], outside=True))
        else:
            theirs.append(whole)

    archive += [(BELT, whole.replace(FENCE, BELT)) for name, whole in archive if name == FENCE]
    lumps[TEX] = texture_lump(plain)
    # a trigger is a sign, its face in the plane of the wall at x 384
    move_model(lumps, faces, SIGN, (8, -912, 16))
    # and another lies on the water at z -296, in which its under side is
    move_model(lumps, faces, SLAB, (-452, -1238, -216))
    lumps[FACES] = bytes(faces)
    walls = ['{\n"classname" "func_wall"\n"model" "*%d"\n}' % m for m in (SIGN, SLAB)]
    lumps[ENT] = "\n".join(keep + walls).encode("latin-1") + b"\0"
    quake = write_bsp(29, lumps)

    lumps[TEX] = texture_lump(theirs)
    for f in range(len(faces) // 20):
        o = struct.unpack("<i", faces[f * 20 + 16:f * 20 + 20])[0]
        if o > 0:
            faces[f * 20 + 16:f * 20 + 20] = struct.pack("<i", o * 3)
    # another is a tank of water here: a door that is a liquid (test_pane)
    info = bytearray(lumps[TEXINFO])
    water = next(i for i, t in enumerate(texs) if t and t[0][:6] == b"*water")
    first, count = struct.unpack("<ii", lumps[MODELS][TANK * 64 + 56:TANK * 64 + 64])
    for f in range(first, first + count):
        t = struct.unpack("<h", faces[f * 20 + 10:f * 20 + 12])[0]
        faces[f * 20 + 10:f * 20 + 12] = struct.pack("<h", len(info) // 40)
        info += info[t * 40:t * 40 + 32] + struct.pack("<ii", water, 1)
    lumps[TEXINFO] = bytes(info)
    lumps[FACES] = bytes(faces)
    lumps[LIGHT] = bytes(v for b in lumps[LIGHT] for v in (b, b, b))
    # (a list longer than any one word of a script may be; and what only
    # Half-Life's game knows)
    away = "".join("\\sierra\\half-life\\valve\\none%02d.wad;" % i for i in range(40))
    world = keep[0][:-1] + '"wad" "%s\\hl\\TEST.WAD"\n"skyname" "none"\n"MaxRange" "4096"\n}' % away
    more = ['{\n"classname" "monster_scientist"\n"origin" "0 0 0"\n"renderamt" "255"\n}',
            '{\n"classname" "env_sprite"\n"model" "sprites/x.spr"\n}']
    lumps[ENT] = "\n".join([world] + keep[1:] + more).encode("latin-1") + b"\0"
    theirs = write_bsp(30, lumps)

    def played(to):
        # (a door as glass, moved to before where the player starts)
        own = ['{\n"classname" "test_box"\n"origin" "480 -220 70"\n}',
               '{\n"classname" "test_glass"\n"origin" "190 -780 36"\n}',
               '{\n"classname" "test_clock"\n"origin" "10 -20 30"\n"message" "%s"\n}' % to,
               '{\n"classname" "test_gate"\n"origin" "0 0 0"\n"message" "%s"\n}' % to,
               '{\n"classname" "info_landmark"\n"targetname" "mark"\n"origin" "%s"\n}' % (
                   "64 0 0" if to else "64 0 8")]
        lumps[ENT] = "\n".join([world] + keep[1:] + own).encode("latin-1") + b"\0"
        return write_bsp(30, lumps)

    lumps[TEX], own = texture_lump(sea), lumps[TEX]
    pales = played("")
    lumps[TEX] = own

    # and one from under the sky, with a camera that wants the player at once
    under = [re.sub(r'"origin" "[^"]*"', '"origin" "60 900 96"', e)
             if '"info_player_start"' in e else e for e in keep[1:]]
    under.append('{\n"classname" "trigger_camera"\n"origin" "60 900 96"\n}')
    lumps[ENT] = "\n".join([re.sub(r'\n"sounds" "[^"]*"', "", world.replace('"none"', '"test"'))
                             .replace("{", '{\n"sounds" "2"', 1)] + under).encode("latin-1") + b"\0"
    outside = write_bsp(30, lumps)

    write_pack(out + "/quake/id1/pak1.pak", [("maps/hltest.bsp", quake)])
    write_pack(out + "/level.pak", [("maps/hltest.bsp", theirs),
                                    ("test.wad", wad3(archive))])
    write_pack(out + "/hl/valve/pak0.pak", [
        ("maps/hltest.bsp", theirs), ("test.wad", wad3(archive)),
        ("gfx.wad", wad3([])), ("gfx/palette.lmp", b"\xff" * 768),
        ("gfx/conback.lmp", b"\0" * 8), ("quake.rc", b"quit\n"),
        ("default.cfg", b"unbindall\nhost_speeds 1\n"), ("config.cfg", b"quit\n")])
    os.makedirs(out + "/hl/valve/maps", exist_ok=True)
    os.makedirs(out + "/hl/id1", exist_ok=True)
    open(out + "/hl/valve/liblist.gam", "w").write('game "Half-Life"\n')
    open(out + "/hl/valve/maps/hltest.bsp", "wb").write(theirs)
    os.makedirs(out + "/game/maps", exist_ok=True)
    open(out + "/game/maps/hltest1.bsp", "wb").write(played("hltest2"))
    open(out + "/game/maps/hltest2.bsp", "wb").write(played(""))
    open(out + "/game/maps/hltest3.bsp", "wb").write(outside)
    open(out + "/game/maps/hltest4.bsp", "wb").write(pales)
    # (a name as long as the other, in the level and in the archive)
    open(out + "/game/maps/hltest5.bsp", "wb").write(played("").replace(FENCE, BELT))
    hud(out + "/game")
    sky_box(out + "/game")
    for d in ("quake", "hl"):
        link = out + "/" + d + "/id1/pak0.pak"
        if not os.path.lexists(link):
            os.symlink(os.path.abspath(sys.argv[1]), link)


main()
