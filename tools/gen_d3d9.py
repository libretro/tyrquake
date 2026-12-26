#!/usr/bin/env python3
"""gen_d3d9.py: Direct3D 9 bytecode of one shader, for shader models 2 and 3.

   gen_d3d9.py <name> <source.vert|.frag> <output.h> [3]
   gen_d3d9.py --check

The 3 has it made for shader model 3 alone.  --check fails where a header in
the tree is not of the source in the tree; it needs none of the tools.

The GLSL goes to SPIR-V (GLSLANG, glslang), to HLSL (SPIRV_CROSS,
spirv-cross) and from there through FXC: fxc of the Windows SDK or, elsewhere,
a script that starts it under Wine.  The HLSL is written nowhere.  What the
device (common/hw_d3d9.c) goes by:

  - the constant block is c0 up, as it lies in hw_consts_t, and half a pixel
    in clip units is a vertex shader's c8;
  - inputs are TEXCOORDn by their location;
  - for shader model 2 an input of bytes is read as D3DCOLOR, blue first,
    which every device has, and not as UBYTE4N, which one may not.
"""
import hashlib
import os
import re
import struct
import subprocess
import sys
import tempfile


def flat(path):
    """The source with what it includes in place, which glslang does not do
    without an extension the sources do not ask for."""
    out = ""
    for line in open(path):
        name = re.match(r'#include "(.*)"', line)
        out += open(os.path.join(os.path.dirname(path), name.group(1))).read() if name else line
    return out


def digest(path):
    return hashlib.sha256(flat(path).encode()).hexdigest()


def check():
    shaders = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "common", "shaders")
    headers = sorted(os.listdir(os.path.join(shaders, "generated", "d3d9")))
    stale = 0
    for name in headers:
        head = open(os.path.join(shaders, "generated", "d3d9", name)).read(400)
        source = re.match(r"/\* (\S+) - made by", head).group(1)
        if re.search(r"source-sha256: (\w+)", head).group(1) != digest(os.path.join(shaders, "src", source)):
            print("%s is older than %s: run tools/shaders_regen.sh" % (name, source))
            stale = 1
    print("d3d9: %d headers looked at" % len(headers))
    sys.exit(stale)


def tool(var, default, *args, **kw):
    cmd = [os.environ.get(var) or default] + list(args)
    done = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **kw)
    if done.returncode:
        sys.exit("%s failed:\n%s" % (" ".join(cmd), done.stdout.decode("latin-1")))
    return done.stdout.decode("latin-1")


def registers(hlsl):
    """The constant buffer as globals at the registers it lies at: fxc packs
    a buffer's members where it likes in a Direct3D 9 shader."""
    hlsl, n = re.subn(r"cbuffer HwBlock : register\(b0\)\n\{\n(.*?)\n\};",
                      lambda m: m.group(1).replace("packoffset", "register"), hlsl, flags=re.S)
    if n != 1 and "packoffset" in hlsl:
        sys.exit("the constant block is not as it was")
    return hlsl.replace("uniform float4 gl_HalfPixel;",
                        "uniform float4 gl_HalfPixel : register(c8);")


def bytes_as_color(hlsl):
    return re.sub(r"= (stage_input\.a_(?:color|pos[01]|normal[01]));", r"= \1.zyxw;", hlsl)


def strip(code):
    """Without the comments, where fxc has the names."""
    words = struct.unpack("<%dI" % (len(code) // 4), code)
    out, i = [], 0
    while i < len(words):
        if words[i] & 0xFFFF == 0xFFFE:
            i += words[i] >> 16 & 0x7FFF
        else:
            out.append(words[i])
        i += 1
    return out


def main():
    if sys.argv[1:] == ["--check"]:
        check()
    name, source, header = sys.argv[1:4]
    stage = source.rsplit(".", 1)[1]
    kind = "vs" if stage == "vert" else "ps"
    out = ["/* %s - made by tools/shaders_regen.sh, do not edit" % os.path.basename(source),
           " * built by: tools/gen_d3d9.py, fxc",
           " * source-sha256: " + digest(source),
           " */"]
    with tempfile.TemporaryDirectory() as tmp:
        spv = os.path.join(tmp, "s.spv")
        glsl = os.path.join(tmp, "s." + stage)
        with open(glsl, "w") as f:
            f.write(flat(source))
        raw = os.path.join(tmp, "raw.hlsl")
        tool("GLSLANG", "glslang", "-V", "--target-env", "vulkan1.0", "-S", stage, "-o", spv, glsl)
        tool("SPIRV_CROSS", "spirv-cross", "--hlsl", "--shader-model", "30", "--output", raw, spv)
        hlsl = registers(open(raw).read())
        for model in (3,) if sys.argv[4:] == ["3"] else (3, 2):
            with open(os.path.join(tmp, "s.hlsl"), "w") as f:
                f.write(bytes_as_color(hlsl) if model == 2 else hlsl)
            tool("FXC", "fxc", "-nologo", "-T", "%s_%d_0" % (kind, model), "-E", "main", "-O3",
                 "-Fo", "s.cso", "-Fc", "s.asm", "s.hlsl", cwd=tmp)
            used = re.search(r"approximately (.*) used", open(os.path.join(tmp, "s.asm")).read())
            words = strip(open(os.path.join(tmp, "s.cso"), "rb").read())
            out.append("/* %s_%d_0: %s */" % (kind, model, used.group(1)))
            out.append("static const unsigned int d3d9_sm%d_%s[] = {" % (model, name))
            for i in range(0, len(words), 8):
                out.append("    " + "".join("0x%08x," % w for w in words[i:i + 8]))
            out.append("};")
            print("  %s_%d_0: %s" % (kind, model, used.group(1)))
    with open(header, "w", newline="\n") as f:
        f.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
