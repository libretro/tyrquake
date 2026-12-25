#!/usr/bin/env python3
"""damaged_files.py: a game's own files, damaged, for the core to refuse.

  damaged_files.py <pak0.pak> <name in the pack> <count> <out dir> [seed [base pak]]

Writes <out dir>/NNN/id1/pak1.pak for each variant, holding the one
damaged file (a later pack overrides an earlier one), and links pak0.pak
beside it.  With a base pak, that one is pak0.pak, the other is linked as
pak1.pak and the damaged file goes into pak2.pak.  The damage: the file cut short three ways, then in turn a
few bytes changed in its header, a header number set to an extreme,
bytes changed anywhere, and a run of 0xff.  The same seed gives the same
files.  progs.dat gets three more: a function that runs past the last
statement, one that loops there for ever, and one that is a builtin
where the game calls a program.
"""
import os
import random
import struct
import sys


def read_pack(path):
    src = open(path, "rb").read()
    dirofs, dirlen = struct.unpack("<ii", src[4:12])
    files = {}
    for i in range(dirlen // 64):
        e = src[dirofs + i * 64:dirofs + (i + 1) * 64]
        name = e[:56].split(b"\0")[0].decode()
        pos, length = struct.unpack("<ii", e[56:64])
        files[name] = src[pos:pos + length]
    return files


def write_pack(path, name, data):
    entry = name.encode().ljust(56, b"\0") + struct.pack("<ii", 12, len(data))
    with open(path, "wb") as f:
        f.write(b"PACK" + struct.pack("<ii", 12 + len(data), 64) + data + entry)


def variants(data, rnd, count):
    out = [data[:len(data) // 2], data[:64], data[:8]]
    for k in range(count):
        b = bytearray(data)
        kind = k % 4
        if kind == 0:
            for _ in range(rnd.randint(1, 6)):
                b[rnd.randrange(min(256, len(b)))] = rnd.randrange(256)
        elif kind == 1:
            o = rnd.randrange(0, min(200, len(b) - 4)) & ~3
            b[o:o + 4] = struct.pack("<i", rnd.choice(
                [-1, 0x7fffffff, -0x80000000, 0x40000000, 65536, len(b) + 1]))
        elif kind == 2:
            for _ in range(rnd.randint(1, 40)):
                b[rnd.randrange(len(b))] = rnd.randrange(256)
        else:
            o = rnd.randrange(len(b))
            b[o:o + 4] = b"\xff" * 4
        out.append(bytes(b))
    return out


def progs_variants(data):
    """StartFrame, which the server runs each frame, made to misbehave."""
    ofs_st, num_st = struct.unpack("<ii", data[8:16])
    ofs_fn, num_fn, ofs_str = struct.unpack("<iii", data[32:44])
    fn = 0
    for i in range(num_fn):
        name = ofs_str + struct.unpack("<i", data[ofs_fn + i * 36 + 16:ofs_fn + i * 36 + 20])[0]
        if data[name:name + 11] == b"StartFrame\0":
            fn = ofs_fn + i * 36
    last = ofs_st + (num_st - 1) * 8
    out = []
    # OP_STORE_F of a global to itself, OP_GOTO 0, and builtin 1
    for op, first in ((31, num_st - 1), (61, num_st - 1), (0, -1)):
        b = bytearray(data)
        a = 28 if op == 31 else 0
        b[last:last + 8] = struct.pack("<Hhhh", op, a, a, 0)
        b[fn:fn + 4] = struct.pack("<i", first)
        out.append(bytes(b))
    return out


def main():
    if len(sys.argv) < 5:
        print(__doc__)
        return 2
    pak, name, count, outdir = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
    rnd = random.Random(int(sys.argv[5]) if len(sys.argv) > 5 else 1234)
    packs = ([sys.argv[6]] if len(sys.argv) > 6 else []) + [pak]
    files = read_pack(pak)
    if name not in files:
        print("%s is not in %s" % (name, pak))
        return 1
    made = variants(files[name], rnd, count)
    if name == "progs.dat":
        made += progs_variants(files[name])
    for i, v in enumerate(made):
        d = os.path.join(outdir, "%03d" % i, "id1")
        os.makedirs(d, exist_ok=True)
        for k, p in enumerate(packs):
            base = os.path.join(d, "pak%d.pak" % k)
            if not os.path.exists(base):
                try:
                    os.link(p, base)
                except OSError:
                    os.symlink(os.path.abspath(p), base)
        write_pack(os.path.join(d, "pak%d.pak" % len(packs)), name, v)
    return 0


if __name__ == "__main__":
    sys.exit(main())
