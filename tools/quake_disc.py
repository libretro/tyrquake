#!/usr/bin/env python3
"""quake_disc.py <pak0.pak> <out dir>: Quake as its own CD has it.

  <out>/disc.bin, disc.cue   sectors of 2048 bytes and then music; the game
                             is in RESOURCE.1, a program with a pack of more
                             than 4 MB and a small one behind it, by LHA
                             (the track is the one of that level)
  <out>/id1/...              the same packs in a directory

What is in the packs is the test data's, with one level of it.
"""
import heapq
import itertools
import os
import struct
import sys

import halflife_disc
from hexen2_game import read_pack, write_pack

WINDOW, BLOCK, MATCHED = 8192, 60000, 200000


def lengths(count, symbols):
    """Of a Huffman code that has at least two symbols, 16 bits at most"""
    count = dict(count)
    for s in range(symbols):
        if len(count) < 2:
            count.setdefault(s, 1)
    least = 0
    while True:
        order = itertools.count()
        heap = [(max(n, least), next(order), (s,)) for s, n in sorted(count.items())]
        heapq.heapify(heap)
        length = [0] * symbols
        while len(heap) > 1:
            a, b = heapq.heappop(heap), heapq.heappop(heap)
            for s in a[2] + b[2]:
                length[s] += 1
            heapq.heappush(heap, (a[0] + b[0], next(order), a[2] + b[2]))
        if max(length) <= 16:
            return length
        least = max(least * 2, 1)


def codes(length):
    code, out = 0, {}
    for n in range(1, 17):
        for s, l in enumerate(length):
            if l == n:
                out[s] = format(code, "0%db" % n)
                code += 1
        code <<= 1
    return out


def small(length, bits, gap):
    while length and not length[-1]:
        length = length[:-1]
    out, i = format(len(length), "0%db" % bits), 0
    while i < len(length):
        l = length[i]
        out += format(l, "03b") if l < 7 else "1" * (l - 4) + "0"
        i += 1
        if i == gap:
            skip = 0
            while skip < 3 and i < len(length) and not length[i]:
                skip, i = skip + 1, i + 1
            out += format(skip, "02b")
    return out


def tally(things):
    count = {}
    for t in things:
        count[t] = count.get(t, 0) + 1
    return count


def block(tokens):
    """tokens: bytes, and (length, distance)"""
    text = [t if isinstance(t, int) else t[0] + 253 for t in tokens]
    far = [(t[1] - 1).bit_length() for t in tokens if not isinstance(t, int)]
    symbols = lengths(tally(text), 510)
    n = max(s for s in range(510) if symbols[s]) + 1
    runs, i = [], 0             # the lengths, as symbols of their own
    while i < n:
        zeros = 0
        while i + zeros < n and not symbols[i + zeros]:
            zeros += 1
        if zeros > 19:
            runs.append((2, format(zeros - 20, "09b")))
        elif zeros > 2:
            zeros = min(zeros, 18)
            runs.append((1, format(zeros - 3, "04b")))
        elif zeros:
            zeros = 1
            runs.append((0, ""))
        else:
            runs.append((symbols[i] + 2, ""))
        i += max(zeros, 1)
    first = lengths(tally(r[0] for r in runs), 19)
    code, by, away = codes(first), codes(symbols), None
    out = [format(len(tokens), "016b"), small(first, 5, 3), format(n, "09b")]
    out += [code[s] + more for s, more in runs]
    if far:
        distances = lengths(tally(far), 14)
        away = codes(distances)
        out.append(small(distances, 4, -1))
    else:
        out.append("0" * 8)     # one of no bits
    for t in tokens:
        if isinstance(t, int):
            out.append(by[t])
        else:
            d = t[1] - 1
            out.append(by[t[0] + 253] + away[d.bit_length()] + (format(d, "b")[1:] if d > 1 else ""))
    return "".join(out)


def lh5(data):
    """Its beginning with matches, and the rest in bytes, for this to be quick"""
    tokens, last, i, out = [], {}, 0, []
    while i < min(len(data), MATCHED):
        at, key = last.get(data[i:i + 3], -WINDOW), data[i:i + 3]
        last[key] = i
        n = 0
        if len(key) == 3 and i - at <= WINDOW and at >= 0:
            while n < 256 and i + n < len(data) and data[at + n] == data[i + n]:
                n += 1
        tokens.append((n, i - at) if n > 2 else data[i])
        i += max(n, 1) if n > 2 else 1
    tokens += data[i:]
    for i in range(0, len(tokens), BLOCK):
        out.append(block(tokens[i:i + BLOCK]))
    bits = "".join(out)
    bits += "0" * (-len(bits) % 8)
    return int(bits, 2).to_bytes(len(bits) // 8, "big")


def crc16(data):
    table = []
    for i in range(256):
        for _ in range(8):
            i = i >> 1 ^ (0xa001 if i & 1 else 0)
        table.append(i)
    c = 0
    for b in data:
        c = c >> 8 ^ table[(c ^ b) & 255]
    return c


def member(name, data, level, packed=True):
    body, more = lh5(data) if packed else data, b""
    if level:
        more = struct.pack("<B2sH", 0x40, b"\x20\0", 0)     # one more head, of no use
    head = (b"-lh5-" if packed else b"-lh0-") + struct.pack(
        "<IIIBBB", len(body) + len(more), len(data), 0, 0x20, level, len(name)) + name
    head += struct.pack("<H", crc16(data)) + (b"M" + struct.pack("<H", len(more)) if level else b"")
    return bytes([len(head), sum(head) & 255]) + head + more + body


def main():
    pack, out = sys.argv[1:]
    have = read_pack(pack)
    files = {n: d for n, d in have.items() if n == "maps/e1m1.bsp" or n.startswith("maps/b_")
             or not n.endswith((".bsp", ".dem"))}
    large, little = write_pack(files), write_pack({"quake.rc": b"exec default.cfg\nexec autoexec.cfg\nexec open.cfg\n"})
    assert len(large) > 5 << 20
    level = b"map e1m1\n"
    setup = b"MZ" + b"LHA's SFX ".ljust(500, b"\x90") + b"-lh5- of a head that is none"
    setup += member(b"README.TXT", b"nothing of the game's", 0)
    setup += member(b"ID1\\PAK0.PAK", large, 0) + member(b"ID1\\PAK1.PAK", little, 1)
    setup += member(b"ID1\\OPEN.CFG", level, 0, False) + b"\0"
    os.makedirs(os.path.join(out, "id1"), exist_ok=True)
    open(os.path.join(out, "id1", "pak0.pak"), "wb").write(large)
    open(os.path.join(out, "id1", "pak1.pak"), "wb").write(little)
    open(os.path.join(out, "id1", "open.cfg"), "wb").write(level)
    image = os.path.join(out, "disc.bin")
    halflife_disc.iso(image, {"INSTALL.BAT": b"deice\r\n", "RESOURCE.1": setup})
    at = os.path.getsize(image) // 2048
    print(open(image, "rb").read().index(b"MZLHA"))     # (where its damage is to be)
    sound = b"".join(struct.pack("<2h", *[(i * 300) % 20000 - 10000] * 2) for i in range(588 * 150))
    open(image, "ab").write(sound)
    open(os.path.join(out, "disc.cue"), "w").write(
        'FILE "disc.bin" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n'
        "  TRACK 06 AUDIO\n    PREGAP 00:02:00\n    INDEX 01 %02d:%02d:%02d\n"
        % (at // 4500, at // 75 % 60, at % 75))


if __name__ == "__main__":
    main()
