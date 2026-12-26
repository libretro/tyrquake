#!/usr/bin/env python3
"""mission_packs.py <id1/pak0.pak> <out dir>: stand-ins for Quake's two
mission packs, for the tests of what is theirs in the engine, which is the
status bar, the menus and what `give` gives.

  <out>/id1/pak0.pak       the test data
  <out>/hipnotic/pak0.pak  the pictures that the status bar of Scourge of
  <out>/rogue/pak0.pak     Armagon and of Dissolution of Eternity want, each
                           a square with an edge of its own colour, and the
                           file by which a full version is known
"""
import os
import re
import shutil
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True
from hexen2_game import read_pack, write_pack  # noqa: E402

SIZES = {"r_invbar1": (320, 24), "r_invbar2": (320, 24), "r_teambord": (24, 24)}


def names(game):
    """What Sbar_Init asks for where it is this game"""
    text = open(os.path.join(HERE, "..", "common", "sbar.c")).read()
    at = text.index("    if (%s) {" % game)
    text = text[at:text.index("\n    }\n", at)]
    out = []
    for name in re.findall(r'Draw_PicFromWad\((?:va\()?"(\w+|[\w%]+)"', text):
        out += [name.replace("%i", str(i)) for i in range(1, 6)] if "%i" in name else [name]
    return out


def picture(w, h, n):
    edge, mid = 16 * (n % 13) + 12, 16 * (n * 5 % 13) + 6
    return struct.pack("<2i", w, h) + bytes(
        edge if x < 1 or y < 1 or x == w - 1 or y == h - 1 else mid + (x + y) % 4
        for y in range(h) for x in range(w))


def with_pictures(wad, extra):
    """gfx.wad with these behind its own"""
    count, table = struct.unpack_from("<2i", wad, 4)
    entries = [wad[table + 32 * i:table + 32 * i + 32] for i in range(count)]
    body = bytearray(wad[:table])
    for i, name in enumerate(extra):
        w, h = SIZES.get(name, (32 if "prox" not in name and name.startswith("inva") else 24, 16))
        data = picture(w, h, i)
        body += bytes(-len(body) % 4)
        entries.append(struct.pack("<3i2B2x16s", len(body), len(data), len(data), 0x42, 0, name.encode()))
        body += data
    body += bytes(-len(body) % 4)
    struct.pack_into("<2i", body, 4, len(entries), len(body))
    return bytes(body) + b"".join(entries)


def main():
    src, out = sys.argv[1:]
    have = read_pack(src)
    os.makedirs(os.path.join(out, "id1"), exist_ok=True)
    shutil.copy(src, os.path.join(out, "id1", "pak0.pak"))
    for game in ("hipnotic", "rogue"):
        want = names(game)
        assert len(want) > 10
        os.makedirs(os.path.join(out, game), exist_ok=True)
        with open(os.path.join(out, game, "pak0.pak"), "wb") as f:
            f.write(write_pack({"gfx/pop.lmp": b"stand-in",
                                "gfx.wad": with_pictures(have["gfx.wad"], want)}))


if __name__ == "__main__":
    main()
