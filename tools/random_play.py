#!/usr/bin/env python3
"""random_play.py <level> <seed> <directory> [quake|hexen2|portals]

What somebody would press who knows nothing of the game: he walks, turns,
shoots with whatever he has, jumps, and uses things, the same for the same
seed.  It is written as rp0.cfg, which goes on in rp1.cfg and so on: a file
is to fit what the console has room for."""
import os
import random
import sys

level, seed, where = sys.argv[1:4]
game = sys.argv[4] if len(sys.argv) > 4 else 'quake'
r = random.Random(level + seed)
lines, files = [], 0


def flush(more):
    global lines, files
    with open(os.path.join(where, 'rp%d.cfg' % files), 'w') as f:
        files += 1
        f.write('\n'.join(lines + (['exec rp%d.cfg' % files] if more else [])) + '\n')
    lines = []


def say(text):
    lines.append(text)
    if sum(map(len, lines)) + len(lines) > 5000:
        flush(True)


def wait(frames):
    for i in range(frames):
        say('wait')


if game != 'quake':
    say('_cl_playerclass %d' % r.randint(1, 5 if game == 'portals' else 4))
for chance, cvar in ((.5, 'r_lightdither 1'), (.5, 'r_coloredlight 1'), (.3, 'r_phongshading 2')):
    if r.random() < chance:
        say(cvar)
say('con_notifytime 0\nskill %d\nmap %s' % (r.randint(0, 3), level))
wait(20)
say('god\nimpulse 9')
wait(10)

KEYS = [('forward', .75), ('attack', .5), ('left', .2), ('right', .25), ('jump', .25),
        ('moveleft', .1), ('back', .08), ('lookup', .05), ('lookdown', .06)]
if game != 'quake':
    KEYS.append(('crouch', .12))
down = []
for i in range(130):
    if i % 9 == 0:
        say('impulse %d' % r.randint(1, 8 if game == 'quake' else 4))
    if i % 25 == 24:
        say('impulse 9')
    if game == 'quake' and i == 60:
        say('impulse 255')
    if game != 'quake' and i % 6 == 3:
        say('impulse %d' % r.choice([40, 43, 44, 23] + list(range(100, 116))))
    for k in down:
        say('-' + k)
    down = [k for k, chance in KEYS if r.random() < chance]
    for k in down:
        say('+' + k)
    wait(r.randint(8, 28))
flush(False)
