#!/usr/bin/env python3
"""hexen2_game.py <id1/pak0.pak> <out dir>: a very small game for the tests
of what plays Hexen II, out of the test data, which is for Quake.

  <out>/data1/pak0.pak   one of its levels three times, as Hexen II has them, some
                         of its models, pictures and tables that are made
                         here, and a game program that is put together here
  <out>/disc.iso         the same on a disc
  <out>/one.cue, .bin    the disc with all that its sectors have, and two
                         tones behind it, in one file
  <out>/many.cue, ...    the same with a file for each track
  <out>/caps/data1/...   the game with a file named in capitals beside its pack

The program (its variables are placed as common/h2_local.h says that those
of the game's version 1.11 are) has things that turn and come and go, walls
that light comes through, shots, sparks and smoke, and a way from one level
to the other and back.  A third level has only what is left to the level for
good: a glass before the player, and a box around him that is seen from the
outside alone.
"""
import math
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True
import halflife_disc
import midi_test  # noqa: E402

CRC_V111 = 38488
OPS = dict(DONE=0, MUL_F=1, MUL_VF=4, ADD_F=6, ADD_V=7, SUB_F=8, EQ_F=10,
           LT=22, GT=23, LOAD_F=24, LOAD_V=25, LOAD_S=26, LOAD_ENT=27,
           ADDRESS=30, STORE_F=31, STORE_V=32, STORE_S=33, STORE_ENT=34,
           STOREP_F=37, STOREP_V=38, STOREP_S=39, STOREP_ENT=40, STOREP_FNC=42,
           RETURN=43, IFNOT=50, CALL=51, GOTO=61)
KINDS = {"float": ("F", 2), "vec3_t": ("V", 3), "h2_string_t": ("S", 1),
         "int": ("ENT", 4), "h2_func_t": ("FNC", 6)}


def members(struct_end):
    """name -> (kind, place) of one of the header's structures"""
    text = open(os.path.join(HERE, "..", "common", "h2_local.h")).read()
    end = text.index("} " + struct_end + ";")
    text = re.sub(r"/\*.*?\*/", "", text[text.rindex("typedef struct", 0, end):end], flags=re.S)
    at, out = 0, {}
    for kind, name, many in re.findall(r"(\w+)\s+(\w+)(?:\[(\d+)\])?;", text):
        out[name] = (kind, at)
        at += (3 if kind == "vec3_t" else 1) * int(many or 1)
    return out, at


class Program:
    """A progs.dat: what is computed goes into a new global each time"""

    def __init__(self):
        self.globals, n = members("globalvars_v111_t")
        self.fields, self.numfields = members("h2_entvars_t")
        self.words = [0] * n
        self.text = b"\0"
        self.texts = {}
        self.statements = [(0, 0, 0, 0)]
        self.functions = [(0, 0, "")]
        self.defs = []
        self.known = {}
        for name, (kind, at) in self.globals.items():
            if name != "pad":
                self.defs.append((KINDS[kind][1], at, name))
        self.builtins = {}
        self.fieldplaces = {}

    def string(self, s):
        if s not in self.texts:
            self.texts[s] = len(self.text)
            self.text += s.encode() + b"\0"
        return self.texts[s]

    def new(self, *words):
        self.words += words
        return len(self.words) - len(words)

    def const(self, v):
        if v not in self.known:
            if isinstance(v, str):
                self.known[v] = self.new(self.string(v))
            elif isinstance(v, tuple):
                self.known[v] = self.new(*struct.unpack("<3i", struct.pack("<3f", *v)))
            else:
                self.known[v] = self.new(*struct.unpack("<i", struct.pack("<f", v)))
        return self.known[v]

    def var(self, name):
        return self.globals[name][1]

    def field(self, name):
        if name not in self.fieldplaces:
            self.fieldplaces[name] = self.new(self.fields[name][1])
        return self.fieldplaces[name]

    def op(self, name, a=0, b=0, c=0):
        self.statements.append((OPS[name], a, b, c))
        return len(self.statements) - 1

    def do(self, name, a, b, words=1):
        to = self.new(*[0] * words)
        self.op(name, a, b, to)
        return to

    def get(self, ent, name):
        kind = KINDS[self.fields[name][0]][0]
        return self.do("LOAD_" + kind, ent, self.field(name), 3)

    def set(self, ent, name, value):
        """value: a place, or ("what", constant)"""
        if isinstance(value, tuple) and value[0] == "is":
            value = self.const(value[1])
        kind = KINDS[self.fields[name][0]][0]
        self.op("STOREP_" + kind, value, self.do("ADDRESS", ent, self.field(name)))

    def call(self, what, *args):
        """a builtin by its number, or a function's place"""
        if isinstance(what, int):
            if what not in self.builtins:
                self.functions.append((-what, 0, "builtin%d" % what))
                self.builtins[what] = self.new(len(self.functions) - 1)
            what = self.builtins[what]
        else:
            what = self.known[what]
        for i, a in enumerate(args[2:]):
            self.op("STORE_V", a, 4 + 3 * (i + 2))
        self.statements.append((OPS["CALL"] + len(args), what,
                                args[0] if args else 0, args[1] if len(args) > 1 else 0))

    def told(self, what, *args):
        """what a call gives, as it is"""
        self.call(what, *args)
        to = self.new(0, 0, 0)
        self.op("STORE_V", 1, to)
        return to

    def when(self, cond, body):
        at = self.op("IFNOT", cond)
        body()
        o, a, _, c = self.statements[at]
        self.statements[at] = (o, a, len(self.statements) - at, c)

    def function(self, name, body):
        place = self.known.setdefault(("f", name), self.new(0))
        self.functions.append((len(self.statements), 0, name))
        self.words[place] = len(self.functions) - 1
        if name in self.globals:
            self.words[self.var(name)] = len(self.functions) - 1
        else:
            self.defs.append((6, place, name))
        if body:
            body()
        self.op("DONE")

    def declare(self, name):
        return self.known.setdefault(("f", name), self.new(0))

    def write(self):
        strings = [(self.string(n)) for _, _, n in self.defs]
        fstrings = [self.string(n) for _, _, n in self.functions]
        fields = [(KINDS[k][1], at, self.string(n)) for n, (k, at) in self.fields.items()]
        parts = [
            b"".join(struct.pack("<4H", o, a, b, c) for o, a, b, c in self.statements),
            struct.pack("<HHi", 0, 0, 0)
            + b"".join(struct.pack("<HHi", k, at, s) for (k, at, _), s in zip(self.defs, strings)),
            struct.pack("<HHi", 0, 0, 0) + b"".join(struct.pack("<HHi", *f) for f in fields),
            b"".join(struct.pack("<7i8B", first, 0, 0, 0, s, 0, 0, *[0] * 8)
                     for (first, _, _), s in zip(self.functions, fstrings)),
            self.text + b"\0" * 4,
            struct.pack("<%di" % len(self.words), *self.words)]
        counts = [len(self.statements), len(self.defs) + 1, len(fields) + 1,
                  len(self.functions), len(self.text) + 2, len(self.words)]
        at, head = 60, struct.pack("<2i", 6, CRC_V111)
        for p, n in zip(parts, counts):
            head += struct.pack("<2i", at, n)
            at += len(p) + (-len(p) & 3)
        return head + struct.pack("<i", self.numfields) + b"".join(
            p + b"\0" * (-len(p) & 3) for p in parts)


def program():
    p = Program()
    me, other, time = p.var("self"), p.var("other"), p.var("time")
    c = p.const
    think, gone, shot = (p.declare(n) for n in ("thing_think", "gone", "shot_touch"))

    def later(ent, seconds, what):
        p.set(ent, "think", what)
        p.set(ent, "nextthink", p.do("ADD_F", time, c(seconds)))

    def turn():
        p.set(me, "angles", p.do("ADD_V", p.get(me, "angles"), c((0.0, 9.0, 0.0)), 3))
        p.set(me, "frame", p.do("SUB_F", c(1.0), p.get(me, "frame")))
        p.when(p.do("GT", p.told(7), c(0.9)), lambda: p.call(  # particle
            48, p.get(me, "origin"), c((0.0, 0.0, 40.0)), c(73.0), c(8.0)))
        later(me, 0.1, think)
    p.function("thing_think", turn)
    p.function("gone", lambda: p.call(15, me))

    def hit():
        p.call(81, p.get(me, "origin"), c(144.0), c(120.0), c(10.0))  # particleexplosion
        smoke(p.get(me, "origin"), 3.0)
        p.call(15, me)

    def smoke(at, kind):
        for i in range(3):  # starteffect: smoke, and what has no sprite
            p.call(88, c(kind + i), at, c((0.0, 0.0, 8.0)), c(0.05))
    p.function("shot_touch", hit)

    def world():
        for name in ("paladin", "crusader", "necro", "assassin", "succubus"):
            p.call(20, c("models/%s.mdl" % name))
        for name in ("models/test.mdl", "models/holes.mdl", "models/over.mdl", "models/gun.mdl",
                     "models/shell.mdl", "models/tint.mdl"):
            p.call(20, c(name))
        p.call(19, c("test.wav"))
        for i in range(12):
            p.call(35, c(float(i)), c("m" if i != 1 else "mnopqrstsrqpon"))
        p.call(35, c(63.0), c("a"))
    p.function("worldspawn", world)
    p.function("info_player_start", None)

    def thing(model, flags, scale, light):
        def make():
            p.call(3, me, c(model))
            p.call(4, me, c((-8.0, -8.0, 0.0)), c((8.0, 8.0, 24.0)))
            p.set(me, "solid", ("is", 2.0))
            p.set(me, "movetype", ("is", 0.0))
            p.set(me, "drawflags", ("is", flags))
            p.set(me, "scale", ("is", scale))
            p.set(me, "abslight", ("is", light))
            later(me, 0.1, think)
        return make
    p.function("test_plain", thing("models/test.mdl", 0.0, 0.0, 0.0))
    p.function("test_large", thing("models/test.mdl", 7.0, 1.8, 1.0))
    p.function("test_over", thing("models/test.mdl", 128.0, 1.3, 0.0))
    p.function("test_holes", thing("models/holes.mdl", 0.0, 0.0, 0.0))
    p.function("test_odd", thing("models/over.mdl", 0.0, 0.0, 0.0))
    p.function("test_tint", thing("models/tint.mdl", 0.0, 0.0, 0.0))

    def wall(flags):
        def make():
            p.set(me, "solid", ("is", 4.0))
            p.set(me, "movetype", ("is", 7.0))
            p.call(3, me, p.get(me, "model"))
            p.set(me, "drawflags", ("is", flags))
            p.set(me, "abslight", ("is", 0.7))
        return make
    p.function("test_wall", wall(0.0))
    p.function("test_lit", wall(7.0))
    p.function("test_glass", wall(128.0))

    def still(flags):
        def make():
            p.call(3, me, p.get(me, "model"))
            p.call(2, me, p.get(me, "origin"))
            p.set(me, "drawflags", ("is", flags))
            p.set(me, "abslight", ("is", 0.6))
            p.call(69, me)  # makestatic
        return make
    p.function("test_portal", still(135.0))
    p.function("test_shell", still(128.0))

    for name in ("main", "StartFrame", "PlayerPostThink", "ClientDisconnect", "ClassChangeWeapon"):
        p.function(name, None)
    p.function("ClientConnect", lambda: p.call(23, c("TEST a player\n")))
    p.function("ClientKill", lambda: p.call(46, c("restart restore\n")))

    def place():
        spot = p.told(18, p.var("world"), p.field("classname"), c("info_player_start"))
        p.call(2, me, p.get(spot, "origin"))
        p.set(me, "angles", p.get(spot, "angles"))
        p.set(me, "fixangle", ("is", 1.0))

    def put():
        for name, v in (("classname", "player"), ("health", 100.0), ("max_health", 100.0),
                        ("takedamage", 2.0), ("solid", 3.0), ("movetype", 3.0), ("flags", 8.0),
                        ("friction", 1.0), ("view_ofs", (0.0, 0.0, 50.0)), ("bluemana", 40.0),
                        ("greenmana", 30.0), ("max_mana", 100.0), ("weaponmodel", "models/gun.mdl"),
                        ("cnt_torch", 3.0), ("cnt_haste", 1.0), ("level", 1.0), ("hull", 1.0)):
            p.set(me, name, ("is", v))
        p.call(3, me, c("models/paladin.mdl"))
        p.call(4, me, c((-16.0, -16.0, 0.0)), c((16.0, 16.0, 56.0)))
        place()
    p.function("PutClientInServer", put)

    def back():
        p.set(me, "health", p.do("SUB_F", p.get(me, "health"), c(1.0)))
        place()
    p.function("ClientReEnter", back)

    def pre():
        impulse = p.get(me, "impulse")

        def shoot():
            p.call(1, p.get(me, "v_angle"))
            e = p.told(14)
            for name, v in (("movetype", 5.0), ("solid", 2.0), ("drawflags", 128.0)):
                p.set(e, name, ("is", v))
            p.set(e, "owner", me)
            p.set(e, "touch", shot)
            p.set(e, "velocity", p.do("MUL_VF", p.var("v_forward"), c(500.0), 3))
            p.call(3, e, c("models/over.mdl"))
            p.call(2, e, p.do("ADD_V", p.get(me, "origin"), c((0.0, 0.0, 40.0)), 3))
            later(e, 4.0, gone)
            p.call(8, me, c(1.0), c("test.wav"), c(1.0), c(1.0))
        p.when(p.do("EQ_F", impulse, c(5.0)), shoot)
        p.when(p.do("EQ_F", impulse, c(6.0)), lambda: smoke(p.do(
            "ADD_V", p.get(me, "origin"), c((60.0, 0.0, 30.0)), 3), 4.0))
        p.when(p.do("EQ_F", impulse, c(7.0)), lambda: p.call(70, c("test2"), c("there")))
        p.when(p.do("EQ_F", impulse, c(8.0)), lambda: p.call(70, c("test1"), c("here")))
        p.when(p.do("EQ_F", impulse, c(23.0)), lambda: p.set(
            me, "cnt_torch", p.do("SUB_F", p.get(me, "cnt_torch"), c(1.0))))
        p.set(me, "impulse", ("is", 0.0))
    p.function("PlayerPreThink", pre)
    return p.write()


def read_pack(path):
    data = open(path, "rb").read()
    at, size = struct.unpack("<2i", data[4:12])
    files = {}
    for i in range(at, at + size, 64):
        where, n = struct.unpack("<2i", data[i + 56:i + 64])
        files[data[i:i + 56].split(b"\0")[0].decode("latin1")] = data[where:where + n]
    return files


def write_pack(files):
    body, names = b"", b""
    for name, data in files.items():
        names += name.encode().ljust(56, b"\0") + struct.pack("<2i", 12 + len(body), len(data))
        body += data
    return b"PACK" + struct.pack("<2i", 12 + len(body), len(names)) + body + names


def box(size):
    """A model: a box about what is 50 above its place"""
    skin = bytes(64 + (x ^ y) % 16 for y in range(16) for x in range(16))
    head = struct.pack("<2i10f8if", 0x4f504449, 6, *[size / 255.0] * 3, *[-size / 2.0] * 2, 50 - size / 2.0,
                       size, 0, 0, 50, 1, 16, 16, 8, 12, 1, 0, 0, size)
    corners = b"".join(struct.pack("<4B", 255 * (i & 1), 255 * (i >> 1 & 1), 255 * (i >> 2), 0)
                       for i in range(8))
    sides = ((0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3))
    return (head + struct.pack("<i", 0) + skin
            + b"".join(struct.pack("<3i", 0, (i & 1) * 15, (i >> 1 & 1) * 15) for i in range(8))
            + b"".join(struct.pack("<4i", 1, *t) for a, b, c, d in sides for t in ((a, b, c), (a, c, d)))
            + struct.pack("<i", 0) + bytes(4) + bytes([255] * 3 + [0]) + b"box".ljust(16, b"\0") + corners)


def seen_through(lumps):
    """Its slime has the name of the water that is seen through, and is by
    the levels' visibility too; the middle of the most of it that has air
    above"""
    base = struct.unpack("<i", lumps[2][:4])[0]
    texture = lambda i: struct.unpack_from("<i", lumps[2], 4 + 4 * i)[0]
    for i in range(base):
        if texture(i) >= 0 and lumps[2][texture(i):texture(i) + 6] == b"*slime":
            lumps[2][texture(i):texture(i) + 16] = b"*lowlight".ljust(16, b"\0")
            liquid = i
    for at in range(0, len(lumps[10]), 28):
        struct.pack_into("<i", lumps[10], at + 4, -1)

    def holds(*at):
        node = 0
        while node >= 0:
            plane, *sides = struct.unpack_from("<i2h", lumps[5], 24 * node)
            *normal, dist = struct.unpack_from("<4f", lumps[1], 20 * plane)
            node = sides[sum(a * b for a, b in zip(at, normal)) < dist]
        return struct.unpack_from("<i", lumps[10], 28 * ~node)[0]

    best = (0,)
    for _, _, first, count, info in struct.iter_unpack("<hhihh8x", lumps[7]):
        if struct.unpack_from("<i", lumps[6], 40 * info + 32)[0] != liquid:
            continue
        corners = []
        for e in struct.unpack_from("<%di" % count, lumps[13], 4 * first):
            v = struct.unpack_from("<2H", lumps[12], 4 * abs(e))[e < 0]
            corners.append(struct.unpack_from("<3f", lumps[3], 12 * v))
        low, high = [[f(c[k] for c in corners) for k in range(3)] for f in (min, max)]
        size = (high[0] - low[0]) * (high[1] - low[1])
        x, y, z = [(a + b) / 2 for a, b in zip(low, high)]
        if all(holds(x + side, y, z + up) == -1 for side in (-40, 0, 40) for up in range(8, 160, 8)):
            best = max(best, (size, x, y, z + 50))
    return best[1:]


def level(bsp, kind):
    """Eight hulls a model, and other things in it"""
    lumps = [bytearray(bsp[a:a + n]) for a, n in struct.iter_unpack("<2i", bsp[4:124])]
    models = b""
    for i in range(0, len(lumps[14]), 64):
        m = lumps[14][i:i + 64]
        heads = struct.unpack("<4i", m[36:52])
        models += m[:36] + struct.pack("<8i", *heads[:3], *[heads[1]] * 5) + m[52:]
    lumps[14] = models
    text = lumps[0].decode("latin1")
    things = re.findall(r"\{[^{}]*\}", text)
    start = next(t for t in things if '"info_player_start"' in t)
    x, y, z = (float(v) for v in re.search(r'"origin" "([^"]*)"', start)[1].split())
    angle = float((re.search(r'"angle" "([^"]*)"', start) or [0, "0"])[1])
    if kind == 4:
        x, y, z = seen_through(lumps)
    fx, fy = math.cos(math.radians(angle)), math.sin(math.radians(angle))
    out = '{\n"classname" "worldspawn"\n"wad" ""\n"CD" "3"\n"MIDI" "tune"\n}\n'
    out += '{\n"classname" "info_player_start"\n"origin" "%d %d %d"\n"angle" "%d"\n}\n' % (x, y, z, angle)
    if kind == 3:
        size = lambda m: sorted(m[i + 3] - m[i] for i in range(3))
        m = min((struct.unpack("<6f", models[i:i + 24]) + (i // 80,) for i in range(80, len(models), 80)),
                key=lambda m: abs(size(m)[1] - 64) + abs(size(m)[2] - 64))
        at = [v - (m[i] + m[i + 3]) / 2 for i, v in enumerate((x + fx * 90, y + fy * 90, z + 50))]
        out += '{\n"classname" "test_portal"\n"model" "*%d"\n"origin" "%d %d %d"\n}\n' % (m[6], *at)
        out += '{\n"classname" "test_shell"\n"model" "models/shell.mdl"\n"origin" "%d %d %d"\n}\n' % (x, y, z)
    kinds = ["test_plain", "test_large", "test_over", "test_holes"]
    through = ["test_holes", "test_odd", "test_over", "test_tint"]
    for i, name in enumerate({1: kinds, 2: kinds[::-1], 3: [], 4: [], 5: through}[kind]):
        side = (i - 1.5) * (14 if kind == 5 else 36)  # (one before another)
        out += '{\n"classname" "%s"\n"origin" "%d %d %d"\n}\n' % (
            name, x + fx * (110 - i * 20 * (kind == 5)) - fy * side,
            y + fy * (110 - i * 20 * (kind == 5)) + fx * side, z)
    for i, t in enumerate(re.findall(r'"model" "(\*\d+)"', text) if kind < 3 else []):
        out += '{\n"classname" "%s"\n"model" "%s"\n}\n' % (("test_wall", "test_lit", "test_glass")[i % 3], t)
    lumps[0] = out.encode("latin1") + b"\0"
    head, body = b"", b""
    for l in lumps:
        head += struct.pack("<2i", 124 + len(body), len(l))
        body += bytes(l) + b"\0" * (-len(l) & 3)
    return struct.pack("<i", 29) + head + body


def picture(w, h, seed):
    return struct.pack("<2i", w, h) + bytes(
        255 if (x * 7 + y * 3 + seed) % 11 == 0 else 32 + (x + y * 2 + seed) % 64
        for y in range(h) for x in range(w))


def nearest(pal, r, g, b, seen={}):
    key = (r >> 2, g >> 2, b >> 2)
    if key not in seen:
        seen[key] = min(range(255), key=lambda i: (pal[i * 3] - r) ** 2
                        + (pal[i * 3 + 1] - g) ** 2 + (pal[i * 3 + 2] - b) ** 2)
    return seen[key]


def tables(pal):
    """How a colour is tinted, and what is seen through another"""
    rgb = [pal[i * 3:i * 3 + 3] for i in range(256)]
    tint, over = bytearray(), bytearray()
    for a in range(256):
        strong, colour = (a & 15) / 15.0, rgb[(a >> 4) * 16 + 12]
        for b in range(256):
            tint.append(nearest(pal, *(int(rgb[b][k] * strong + colour[k] * (1 - strong) * .5)
                                       for k in range(3))))
            over.append(nearest(pal, *((rgb[a][k] + 2 * rgb[b][k]) // 3 for k in range(3))))
    return bytes(tint), bytes(over)


def with_flags(mdl, flags):
    return mdl[:76] + struct.pack("<i", flags) + mdl[80:]


def sheets(out):
    """The disc again, as .cue sheets name it"""
    image = open(os.path.join(out, "disc.iso"), "rb").read()
    data = bytearray()
    for i in range(0, len(image), 2048):
        n = i // 2048 + 150
        data += b"\0" + b"\xff" * 10 + b"\0" + bytes(
            int("%d" % v, 16) for v in (n // 4500, n // 75 % 60, n % 75)) + b"\1"
        data += image[i:i + 2048].ljust(2048, b"\0") + b"\0" * 288

    def tone(hz, frames):
        return b"".join(struct.pack("<2h", v, v) for v in (
            int(9000 * math.sin(2 * math.pi * hz * i / 44100)) for i in range(588 * frames)))
    quiet, low, high = b"\0" * 2352 * 150, tone(441, 300), tone(1050, 300)

    def at(size):
        n = size // 2352
        return "%02d:%02d:%02d" % (n // 4500, n // 75 % 60, n % 75)
    one = open(os.path.join(out, "one.bin"), "wb")
    one.write(data + quiet + low + high)
    second = len(data) + len(quiet)
    open(os.path.join(out, "one.cue"), "w").write(
        'REM made for a test\nFILE "one.bin" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n'
        '  TRACK 02 AUDIO\n    INDEX 00 %s\n    INDEX 01 %s\n  TRACK 03 AUDIO\n    INDEX 01 %s\n'
        % (at(len(data)), at(second), at(second + len(low))))
    # sectors of two sizes in a file, and a short track that is not the last
    short = high[:2352 * 75]
    open(os.path.join(out, "mixed.bin"), "wb").write(image + low + short + low)
    first = len(image) // 2048
    open(os.path.join(out, "mixed.cue"), "w").write(
        'FILE "mixed.bin" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n' + "".join(
            "  TRACK %02d AUDIO\n    INDEX 01 %s\n" % (i + 2, at((first + n) * 2352))
            for i, n in enumerate((0, 300, 375))))
    text = ""
    for i, (body, kind, begin) in enumerate(((data, "MODE1/2352", 0), (quiet + low, "AUDIO", len(quiet)),
                                             (high, "AUDIO", 0))):
        name = "many (Track %d).bin" % (i + 1)
        open(os.path.join(out, name), "wb").write(body)
        text += 'FILE "C:\\images\\%s" BINARY\r\n  TRACK %02d %s\r\n' % (name, i + 1, kind)
        if begin:
            text += "    INDEX 00 00:00:00\r\n"
        text += "    INDEX 01 %s\r\n" % at(begin)
    open(os.path.join(out, "many.cue"), "w", newline="").write(text)


def main():
    pack, out = sys.argv[1:]
    have = read_pack(pack)
    models = sorted((n for n in have if n.endswith(".mdl")), key=lambda n: (len(have[n]), n))
    small = have.get("progs/armor.mdl") or have[models[len(models) // 2]]
    gun = next(have[n] for n in models if re.search(r"progs/v_.*\.mdl", n))
    pal = have["gfx/palette.lmp"]
    files = {"progs.dat": program(), "maps/test1.bsp": level(have["maps/e1m1.bsp"], 1),
             "maps/test2.bsp": level(have["maps/e1m1.bsp"], 2), "gfx.wad": have["gfx.wad"],
             # (where a new game begins)
             "maps/demo1.bsp": level(have["maps/e1m1.bsp"], 1),
             "maps/test3.bsp": level(have["maps/e1m1.bsp"], 3), "models/shell.mdl": box(80.0),
             "maps/test4.bsp": level(have["maps/e1m1.bsp"], 4),
             "maps/test5.bsp": level(have["maps/e1m1.bsp"], 5),
             "gfx/palette.lmp": pal, "gfx/colormap.lmp": have["gfx/colormap.lmp"][:16384] + b"\1",
             "models/test.mdl": with_flags(small, 0), "models/holes.mdl": with_flags(small, 1 << 14),
             "models/over.mdl": with_flags(small, 1 << 12), "models/gun.mdl": gun,
             "models/tint.mdl": with_flags(small, 1 << 15)}
    # (one of the sprites that its smoke and sparks are, and not the rest)
    sprite = min((n for n in have if n.endswith(".spr")), key=lambda n: (len(have[n]), n))
    files["models/whtsmk1.spr"] = files["models/grnsmk1.spr"] = have[sprite]
    files["gfx/tinttab.lmp"], files["gfx/tinttab2.lmp"] = tables(pal)
    for name in ("paladin", "crusader", "necro", "assassin", "succubus"):
        files["models/%s.mdl" % name] = have["progs/player.mdl"]
    files["sound/test.wav"] = next(have[n] for n in sorted(have) if n.startswith("sound/weapons/"))
    for name in ("invmove", "invuse", "barmovup", "barmovdn"):
        files["sound/misc/%s.wav" % name] = files["sound/test.wav"]
    files["gfx/menu/conchars.lmp"] = bytes(
        (32 + (x ^ y) % 90) if (x % 8 and y % 8) else 0 for y in range(128) for x in range(256))
    files["gfx/menu/backtile.lmp"] = picture(64, 64, 3)
    files["gfx/menu/conback.lmp"] = picture(320, 200, 5)
    files["gfx/menu/bigfont.lmp"] = files["gfx/menu/bigfont2.lmp"] = picture(160, 80, 1)
    files["gfx/menu/fontsize.lmp"] = bytes([14] * 26)
    names = set()
    for source in ("h2_hud.c", "menu.c", "draw.c"):
        text = open(os.path.join(HERE, "..", "common", source)).read()
        names |= set(re.findall(r'"(gfx/(?:menu/)?\w+\.lmp)"', text))
        block = re.search(r"h2_pics\[\] = \{(.*?)\};", text, re.S)
        names |= {"gfx/%s.lmp" % n for n in re.findall(r'"(\w+)"', block[1])} if block else set()
        block = re.search(r"h2_turning\[\]\[8\] = \{(.*?)\};", text, re.S)
        names |= {"gfx/%s%d.lmp" % (n, i) for n in re.findall(r'"(\w+)"', block[1])
                  for i in range(1, 17)} if block else set()
    names |= {"gfx/artinum%d.lmp" % i for i in range(10)} | {"gfx/arti%02d.lmp" % i for i in range(15)}
    names |= {"gfx/menu/menudot%d.lmp" % i for i in range(1, 9)}
    large = {"topbar1": (160, 46), "topbar2": (160, 46), "btmbar1": (160, 98), "btmbar2": (160, 98),
             "hpchain": (190, 16), "topbumpl": (51, 23), "topbumpm": (32, 7), "topbumpr": (51, 23)}
    for i, name in enumerate(sorted(names)):
        w, h = large.get(os.path.basename(name)[:-4], (28, 28))
        files.setdefault(name, picture(w, h, i))
    files["strings.txt"] = b"".join(b"line %d of the tests\n" % i for i in range(1, 420))
    files["midi/tune.mid"] = midi_test.tune()
    files["default.cfg"] = b"unbindall\n"
    files["hexen.rc"] = b"exec default.cfg\nexec config.cfg\nexec autoexec.cfg\nstuffcmds\n"
    os.makedirs(os.path.join(out, "data1"), exist_ok=True)
    made = write_pack(files)
    open(os.path.join(out, "data1", "pak0.pak"), "wb").write(made)
    halflife_disc.iso(os.path.join(out, "disc.iso"), {"data1/pak0.pak": made})
    sheets(out)
    # as a copy of the game's disc is where capitals make a name another
    os.makedirs(os.path.join(out, "caps", "data1"), exist_ok=True)
    open(os.path.join(out, "caps", "data1", "Strings.txt"), "wb").write(files.pop("strings.txt"))
    open(os.path.join(out, "caps", "data1", "pak0.pak"), "wb").write(write_pack(files))


if __name__ == "__main__":
    main()
