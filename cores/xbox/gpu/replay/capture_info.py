#!/usr/bin/env python3
# SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
"""What a captured Xbox frame (.nvcap, toolkit patch 0020) holds: batches, vertices, triangles, vertex programs and
combiner set-ups used, texture formats, surfaces, clears and flips in order.

  capture_info.py <file.nvcap> [--events]     --events: every clear, flip, surface change and visibility test
"""
import collections
import hashlib
import struct
import sys

if len(sys.argv) < 2 or sys.argv[1].startswith('-'):
    sys.exit(__doc__)
d = open(sys.argv[1], 'rb').read()
u = struct.unpack('<%dI' % (len(d) // 4), d[:len(d) // 4 * 4])
reg, i, batch, idx = {}, 8, 0, 0
prims, fmts, programs, combiners, states, slots = (collections.Counter() for _ in range(6))
prog, load, word = [0] * 544, 0, 0
events, attrs, pages, inline, consts, modes = [], collections.Counter(), 0, 0, 0, collections.Counter()
stages, filters, lods, culls = (collections.Counter() for _ in range(4))
STAGE = ['none', '2D', '3D', 'cube', 'passthru', 'clip plane', 'bump env', 'bump env lum', 'BRDF', 'dot ST', 'dot ZW', 'dot reflect diffuse',
         'dot reflect specular', 'dot STR 3D', 'dot STR cube', 'dependent AR', 'dependent GB', 'dot product', 'dot reflect specular const']
NAMES = {0x1D94: 'CLEAR', 0x12C: 'FLIP_INCREMENT', 0x130: 'FLIP_STALL', 0x210: 'colour surface', 0x214: 'depth surface', 0x208: 'surface format',
         0x17C8: 'visibility clear', 0x17CC: 'visibility on', 0x17D0: 'visibility report', 0x1D8C: 'depth clear value', 0x200: 'clip x', 0x204: 'clip y'}


def program_key():
    s, n = reg.get(0x1EA0, 0), 0
    while s + n < 136 and not prog[(s + n) * 4 + 3] & 1:
        n += 1
    slots[n + 1] += 1
    return hashlib.md5(struct.pack('<%dI' % ((n + 1) * 4), *prog[s * 4:(s + n + 1) * 4])).hexdigest()[:8]


while i < len(u):
    t = u[i]
    i += 1
    if t == ord('M'):
        i += 1025
        pages += 1
    elif t == ord('V'):
        i += 768
        prog = list(u[i:i + 544])
        i += 544
    elif t == ord('F'):
        print('picture: %ux%u, %u bytes a pixel, at %08X' % (u[i + 2], u[i + 3], u[i + 4], u[i]))
        i += 5 + (u[i + 1] * u[i + 3] + 3) // 4
    elif t == ord('W'):
        n = u[i]
        i += 1
        for k in range(n):
            m, p = u[i], u[i + 1]
            i += 2
            if m >> 16:
                continue
            reg[m] = p
            if m in NAMES:
                events.append('%4d %s %08X' % (batch, NAMES[m], p))
            if m == 0x1E9C:
                load, word = p, 0
            elif 0xB00 <= m < 0xB80:
                if load * 4 + word < 544:
                    prog[load * 4 + word] = p
                word += 1
            elif 0xB80 <= m < 0xC00:
                consts += 1
            elif m == 0x1810:
                idx += (p >> 24) + 1
            elif m == 0x1800:
                idx += 2
            elif m == 0x1808:
                idx += 1
            elif m == 0x1818:
                inline += 1
            elif m == 0x17FC and p:
                batch += 1
                start = (idx, inline)
                prims[p] += 1
            elif m == 0x17FC:
                modes['program' if reg.get(0x1E94, 0) & 3 == 2 else 'fixed function'] += 1
                programs[program_key()] += 1
                culls['cull %d face %X front %X' % (reg.get(0x308, 0), reg.get(0x39C, 0), reg.get(0x3A0, 0))] += 1
                combiners[hashlib.md5(repr([reg.get(r, 0) for r in list(range(0x260, 0x280, 4)) + list(range(0xAC0, 0xAE0, 4)) + list(range(0x1E40, 0x1E60, 4))
                                            + list(range(0xAA0, 0xAC0, 4)) + [0x288, 0x28C, 0x1E60, 0x1E70]]).encode()).hexdigest()[:8]] += 1
                states[tuple(reg.get(r, 0) for r in (0x300, 0x304, 0x344, 0x348, 0x350, 0x358, 0x30C, 0x354, 0x35C, 0x32C, 0x308))] += 1
                for s in range(4):
                    mode, f = (reg.get(0x1E70, 0) >> (5 * s)) & 31, reg.get(0x1B14 + 64 * s, 0)
                    if mode:
                        stages['%d: %s' % (s, STAGE[mode] if mode < len(STAGE) else mode)] += 1
                        c0 = reg.get(0x1B0C + 64 * s, 0)
                        filters['min %d mag %d, %d levels' % (f >> 16 & 255, f >> 24 & 15, reg.get(0x1B04 + 64 * s, 0) >> 16 & 15)] += 1
                        lods['bias %.2f, lod %.2f to %.2f' % (((f & 0x1FFF) ^ 0x1000) / 256 - 16, (c0 >> 18 & 0xFFF) / 256, (c0 >> 6 & 0xFFF) / 256)] += 1
                        fmts['%02X' % ((reg.get(0x1B04 + 64 * s, 0) >> 8) & 255)] += 1
    else:
        break
print('%d batches %s, %d vertices sent by index or run, %d words inline, %d pages, %d constant words' % (batch, dict(prims), idx, inline, pages, consts))
print('transform: %s; %d vertex programs, lengths %s; %d combiner set-ups; %d render states' % (dict(modes), len(programs), dict(sorted(slots.items())), len(combiners), len(states)))
print('texture formats (stages in use): %s' % dict(fmts))
for name, c in (('stage programs', stages), ('filters', filters), ('mip settings', lods), ('culling', culls)):
    print('%s: %s' % (name, '; '.join('%s x%d' % x for x in c.most_common(14))))
c = collections.Counter(e.split(' ', 1)[1] if e[0] == ' ' else e for e in [x[5:] for x in events])
print('events: ' + ', '.join('%s x%d' % (k, v) for k, v in c.most_common(14)))
if '--events' in sys.argv:
    print('\n'.join(events))
