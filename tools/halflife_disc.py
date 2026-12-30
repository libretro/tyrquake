#!/usr/bin/env python3
"""halflife_disc.py <hl.dll> <level dir> <out dir>: the tests' game as it
lies on a disc and as it is once installed.

  <out>/disc.iso      an ISO 9660 image with a setup program: in that the
                      game library and a pack of more than 4 MB, deflated,
                      in the way Half-Life's own is made; the list of the
                      game beside it
  <out>/open.iso      the same files, none of them in a setup program
  <out>/installed/valve/...  the same files in a directory

The two levels are at the very end of the pack.
"""
import os
import random
import struct
import sys
import zlib

SECTOR = 2048


def both(fmt, v):
    return struct.pack("<" + fmt, v) + struct.pack(">" + fmt, v)


def record(name, sector, size, isdir):
    r = b"\0" + both("I", sector) + both("I", size) + b"\0" * 7
    r += bytes([2 if isdir else 0]) + b"\0\0" + both("H", 1) + bytes([len(name)]) + name
    r += b"\0" * (len(r) & 1 ^ 1)
    return bytes([len(r) + 1]) + r


def iso(path, files):
    """files: {"dir/name": data}, one directory deep or two"""
    dirs = {""}
    for name in files:
        while "/" in name:
            name = name.rsplit("/", 1)[0]
            dirs.add(name)
    dirs = sorted(dirs)
    at, where = 18, {}
    for d in dirs:
        where[d] = at
        at += 1
    for name in sorted(files):
        where[name] = at
        at += -(-len(files[name]) // SECTOR)
    out = open(path, "wb")
    root = record(b"\0", where[""], SECTOR, True)
    volume = b"\1CD001\1\0" + b" " * 32 + b"TEST".ljust(32) + b"\0" * 8 + both("I", at)
    volume = volume.ljust(120, b"\0") + both("H", 1) * 2 + both("H", SECTOR)
    volume = volume.ljust(156, b"\0") + root
    out.write(b"\0" * SECTOR * 16 + volume.ljust(SECTOR, b"\0")
              + b"\xffCD001\1".ljust(SECTOR, b"\0"))
    for d in dirs:
        up = d.rsplit("/", 1)[0] if "/" in d else ""
        body = record(b"\0", where[d], SECTOR, True) + record(b"\1", where[up], SECTOR, True)
        for name in sorted(list(files) + [x for x in dirs if x]):
            if (name.rsplit("/", 1)[0] if "/" in name else "") == d:
                isdir = name in dirs
                short = name.rsplit("/", 1)[-1].upper()
                body += record((short if isdir else short + ";1").encode(), where[name],
                               SECTOR if isdir else len(files[name]), isdir)
        assert len(body) <= SECTOR
        out.write(body.ljust(SECTOR, b"\0"))
    for name in sorted(files):
        out.write(files[name] + b"\0" * (-len(files[name]) % SECTOR))
    out.close()


def stream(data):
    z = zlib.compressobj(6, zlib.DEFLATED, -15)
    return z.compress(data) + z.flush() + struct.pack("<I", zlib.crc32(data))


def setup(files, copied):
    """A program with streams behind it: one of its own, the script, and the
    files the script tells of"""
    head = b"MZ".ljust(60, b"\0") + struct.pack("<I", 64)
    pe = b"PE\0\0" + struct.pack("<HHIIIHH", 0x14c, 1, 0, 0, 0, 224, 0x10f) + b"\0" * 224
    pe += b".text\0\0\0" + struct.pack("<IIII", 512, 4096, 512, 512) + b"\0" * 16
    exe = (head + pe).ljust(512, b"\0") + b"\xcc" * 512
    exe += b"\xff" * 80                 # what is known of the setup itself
    body, script = b"", b"\0" * 20 + b"%WIN%\\not.this\0"
    for name, data in files:
        s = stream(data)
        rec = b"\0\x80\0" + struct.pack("<III", len(body), len(body) + len(s), 0)
        rec += struct.pack("<I", len(data)) + b"\0" * 20 + struct.pack("<I", zlib.crc32(data))
        script += rec + b"%MAINDIR%\\" + name.replace("/", "\\").encode() + b"\0"
        body += s
    for name, there in copied:
        script += b"\7" * 8 + b"%MAINDIR%\\" + name.replace("/", "\\").encode() + b"\0\0\0"
        script += b"%INST%\\" + there.replace("/", "\\").encode() + b"\0"
    return exe + stream(b"a library of the setup's " * 40) + stream(script + b"\0" * 32) + body


def pack(files):
    body, table = b"", b""
    for name, data in files:
        table += name.encode().ljust(56, b"\0") + struct.pack("<ii", 12 + len(body), len(data))
        body += data
    return b"PACK" + struct.pack("<ii", 12 + len(body), len(table)) + body + table


def model(gun=False):
    """Two cubes, one on top of the other, each on a bone; the upper one
    turns, and rises as he who has it speaks.  Its skin has four colours and
    a hole.  Or a gun: a box that starts less than five units before the eye"""
    out = bytearray(244)

    def put(data):
        while len(out) & 3:
            out.append(0)
        out.extend(data)
        return len(out) - len(data)

    def name(s, n):
        return s.encode().ljust(n, b"\0")

    bones = b""
    for i, z in enumerate((0.0, 40.0)):
        bones += name("bone%d" % i, 32) + struct.pack("<2i6i", i - 1, 0, -1, -1, i - 1, -1, -1, -1)
        bones += struct.pack("<12f", 0, 0, z, 0, 0, 0, *[1 / 64.0] * 6)
    bones = put(bones)
    mouth = put(struct.pack("<2i2f2i", 1, 4, 0, 40, 0, 4))
    box = put(struct.pack("<2i6f", 0, 1, -16, -16, 0, 16, 16, 32))
    # 20 pictures: the upper bone goes round by a turn, in 1/64 of a radian
    turn = [int(k * 402 / 20) for k in range(20)]
    values = struct.pack("<BB20h", 20, 20, *turn)
    anims = put(struct.pack("<6H", *[0] * 6) + struct.pack("<6H", 0, 0, 0, 0, 0, 12) + values)
    # (a gun has a flame as it starts, at its place before it)
    event = put(struct.pack("<3i", 0, 5001, 0) + name("20", 64))
    place = put(name("", 32) + struct.pack("<2i12f", 0, 0, 20, 6, 4, *[0] * 9))
    seq = put(name("turn", 32) + struct.pack("<f10i", 10, 1, 1, 1, int(gun), event, 20, 0, 0, 0, 0)
              + struct.pack("<3f2i6f", 0, 0, 0, 0, 0, -32, -32, 0, 32, 32, 64)
              + struct.pack("<2i2i4f5i", 1, anims, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)[:52])
    group = put(name("default", 32) + name("", 64) + struct.pack("<2i", 0, 0))
    verts, bone, norms, tris, faces = [], b"", [], b"", 0
    for b, half in enumerate((16.0, 12.0)):
        for x in (-half, half):
            for y in (-half, half):
                for z in (0.0, half * 2):
                    verts.append((4.2 + (x > 0) * 14, 2 if y > 0 else -6, -8 + (z > 0) * 6)
                                 if gun else (x, y, z))
                    bone += bytes([b])
    for n in ((1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1)):
        norms.append(n)
    for b in range(2):
        for f, q in enumerate(((4, 5, 7, 6), (2, 3, 1, 0), (6, 7, 3, 2), (0, 1, 5, 4),
                               (5, 1, 3, 7), (0, 4, 6, 2))):
            # a fan of four
            tris += struct.pack("<h", -4)
            for k, (s_, t_) in zip(q, ((0, 0), (0, 63), (63, 63), (63, 0))):
                tris += struct.pack("<4h", k + 8 * b, f, s_, t_)
            faces += 2
    v = put(b"".join(struct.pack("<3f", *p) for p in verts))
    n = put(b"".join(struct.pack("<3f", *p) for p in norms))
    vb = put(bone)
    nb = put(b"\0" * 6)
    t = put(tris + b"\0\0")
    mesh = put(struct.pack("<5i", faces, t, 0, 6, 0))
    part = put(name("cubes", 64) + struct.pack("<if", 0, 32) + struct.pack(
        "<10i", 1, mesh, 16, vb, v, 6, nb, n, 0, 0))
    out.extend(out[part:part + 112] * 2)        # (three to choose from, all alike)
    body = put(name("body", 64) + struct.pack("<3i", 3, 1, part))
    pic = bytes(255 if not gun and 24 <= x < 40 and 24 <= y < 40 else (x >> 5) + 2 * (y >> 5)
                for y in range(64) for x in range(64))
    pal = bytes((250, 40, 40, 40, 230, 60, 60, 80, 250, 240, 230, 70)) + b"\0" * 753 + b"\0\0\xff"
    pic = put(pic + pal)
    tex = put(name("skin.bmp", 64) + struct.pack("<4i", 0x40, 64, 64, pic))
    ref = put(struct.pack("<h", 0))
    head = b"IDST" + struct.pack("<i", 10) + name("test.mdl", 64) + struct.pack("<i", len(out))
    head += struct.pack("<3f6f6fi", 0, 0, 60, -16, -16, 0, 16, 16, 64, *[0] * 6, 0)
    head += struct.pack("<8i", 2, bones, 1, mouth, 1, box, 1, seq) + struct.pack("<2i", 1, group)
    head += struct.pack("<3i3i2i2i", 1, tex, pic, 1, 1, ref, 1, body, int(gun), place) + b"\0" * 24
    assert len(head) == 244, len(head)
    out[:244] = head
    return bytes(out)


def tune(seconds):
    """A tone of 689 Hz as an MPEG file that needs no encoder: layer I, with the
    lowest of its 32 bands as loud all along"""
    bits = "1000".ljust(128, "0") + format(3, "06b")
    bits += "".join(format(500 if i & 1 else 10, "09b") for i in range(12))
    data = int(bits.ljust(132 * 8, "0"), 2).to_bytes(132, "big")
    return (b"\xff\xff\x40\xc0" + data) * (11025 * seconds // 96)


def voice(seconds=4, half=25, loops=False):
    """Seconds as loud as can be, over and over or once"""
    data = bytes(255 if i // half & 1 else 1 for i in range(11025 * seconds // 100 * 100))
    cue = b"cue " + struct.pack("<iiii4siii", 28, 1, 1, 0, b"data", 0, 0, 0) if loops else b""
    return (b"RIFF" + struct.pack("<i", 36 + len(data) + len(cue)) + b"WAVEfmt "
            + struct.pack("<ihhiihh", 16, 1, 1, 11025, 11025, 1, 8)
            + b"data" + struct.pack("<i", len(data)) + data + cue)


def main():
    dll, levels, out = sys.argv[1:4]
    rnd = random.Random(5)
    # (some of it can be made smaller, some cannot)
    filler = b"".join(rnd.randbytes(700) + bytes([i & 255]) * 324 for i in range(5 * 1024))
    src = open(levels + "/hl/valve/pak0.pak", "rb").read()
    ofs, size = struct.unpack("<ii", src[4:12])
    inside = [("filler.bin", filler), ("models/test.mdl", model()), ("models/gun.mdl", model(True)), ("sound/test.wav", voice()), ("sound/vox/test.wav", voice()),
              *(("sound/player/pl_shell%d.wav" % i, voice(1, 10)) for i in (1, 2, 3)),
              ("sound/loop.wav", voice(1, 50, True)), ("sound/tick.wav", voice(1, 10)),
              ("sound/sentences.txt", b"// how it is said\r\nTALK0 test(p200 e50)\r\n"
               b"TALK1 (p50) (e25) test test(p100)\r\nTALK2 test(t50)\r\n")]
    for i in range(size // 64):
        e = src[ofs + i * 64:ofs + (i + 1) * 64]
        at, n = struct.unpack("<ii", e[56:])
        name = e[:56].split(b"\0")[0].decode()
        if name == "test.wad":
            inside.append((name, src[at:at + n]))
    for name in ("hltest1", "hltest2", "hltest3", "hltest4", "hltest5"):
        inside.append(("maps/%s.bsp" % name, open("%s/game/maps/%s.bsp" % (levels, name), "rb").read()))
    for where in ("sprites/", "gfx/env/"):
        for name in sorted(os.listdir(levels + "/game/" + where)):
            inside.append((where + name, open(levels + "/game/" + where + name, "rb").read()))
    game = {
        "valve/liblist.gam": b'game "Half-Life"\r\nstartmap "hltest1"\r\ngamedll "dlls\\hl.dll"\r\n',
        "valve/skill.cfg": b"test_health 5\r\n",
        "valve/decals.wad": open(levels + "/game/decals.wad", "rb").read(),
        "valve/titles.txt": open(levels + "/game/titles.txt", "rb").read(),
        "valve/dlls/hl.dll": open(dll, "rb").read(),
        "valve/pak0.pak": pack(inside),
        "valve/media/Half-Life01.mp3": tune(3),
        "valve/music/track03.wav": voice(2, 10),
    }
    os.makedirs(out, exist_ok=True)
    listed = "valve/liblist.gam"
    packed = [(n, d) for n, d in game.items() if n != listed]
    iso(out + "/disc.iso", {"setup.exe": setup(packed, [(listed, "data/liblist.gam")]),
                            "data/liblist.gam": game[listed], "autorun.inf": b"[autorun]\r\n"})
    iso(out + "/open.iso", dict(game, **{"readme.txt": b"nothing\r\n"}))
    for name, data in game.items():
        os.makedirs(os.path.dirname(out + "/installed/" + name), exist_ok=True)
        open(out + "/installed/" + name, "wb").write(data)


if __name__ == "__main__":
    main()
