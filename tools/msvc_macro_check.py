#!/usr/bin/env python3
"""A macro parameter must not be spelled like the tail of a number in the
macro's own body: MSVC 2005 and 2010 replace it there too (parameter f
and the constant 1.0f gave "bad suffix on number").  Lists every such
macro under the directories given and fails if there is one.

A variable, parameter or field must not be named near, far, huge, small,
interface, pascal or cdecl either: the Windows headers and those
compilers define them away, and the declaration no longer parses
("int i, near;" broke every Windows build).  Listed and failed the same."""
import re, sys, os

define = re.compile(r'^[ \t]*#[ \t]*define[ \t]+(\w+)\(([^)]*)\)(.*)$')
number = re.compile(r'(?<![\w.])\.?\d(?:[eEpP][+-]|[\w.])*')
bad = 0
taken = re.compile(r'^[^#\n]*?\b(?:int|unsigned|short|long|char|float|double|size_t|qboolean|vec_t|vec3_t|byte|\w+_t|struct \w+|\w+ \*)[ \t*]+(?:[\w \t*\[\]=.+-]*,[ \t*]*)*(near|far|huge|small|interface|pascal|cdecl)\b[ \t]*(?:[,;=)\[])')
for top in sys.argv[1:]:
    for d, _, names in os.walk(top):
        for name in names:
            if not name.endswith(('.c', '.h')):
                continue
            path = os.path.join(d, name)
            lines = open(path, encoding='latin-1').read().split('\n')
            if name.endswith('.c') or name.endswith('.h'):
                depth = 0
                for ln, text in enumerate(lines):
                    code = re.sub(r'/\*.*?\*/', ' ', text)
                    code = re.sub(r'"(?:\\.|[^"\\])*"', '""', code)
                    t = taken.match(code)
                    if t and '/*' not in code and not code.lstrip().startswith('*'):
                        print('%s:%d: "%s" is taken by the Windows headers' % (path, ln + 1, t.group(1)))
                        bad += 1
            i = 0
            while i < len(lines):
                m = define.match(lines[i])
                start = i
                if m:
                    body = m.group(3)
                    while body.endswith('\\') and i + 1 < len(lines):
                        i += 1
                        body = body[:-1] + ' ' + lines[i]
                    body = re.sub(r'/\*.*?\*/', ' ', body)
                    body = re.sub(r'"(?:\\.|[^"\\])*"', '""', body)
                    params = [p.strip() for p in m.group(2).split(',') if p.strip()]
                    for n in number.findall(body):
                        for p in params:
                            if p != '...' and len(n) > len(p) and n.endswith(p):
                                if re.fullmatch(r'\.?\d[\d.]*(?:[eE][+-]?\d+)?|0[xX][0-9a-fA-F]+', n[:-len(p)]):
                                    print('%s:%d: macro %s: parameter "%s" ends the number %s'
                                          % (path, start + 1, m.group(1), p, n))
                                    bad += 1
                i += 1
sys.exit(1 if bad else 0)
