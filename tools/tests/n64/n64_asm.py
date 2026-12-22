# SPDX-License-Identifier: GPL-3.0-or-later
"""A tiny VR4300 assembler for the tests' own programs, and the frame of a cartridge file around them.

Every program the tests run is written here in the repository's tests, so no game data and no foreign code is
needed. Encodings come from the instruction tables, which test_n64_mips.py checks against hand-written words.
"""
import os
import re
import struct
import sys

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), os.pardir, os.pardir)
sys.path.insert(0, os.path.join(TOOLS, 'n64'))
import n64_flow as mips  # noqa: E402

ROWS = {r.name: r for r in mips.vr4300.VR4300.rows}
REGS = {n: i for i, n in enumerate(mips._NAMES)}
REGS.update({str(i): i for i in range(32)}, fp=30, r0=0)


def assemble(source, base):
    """(bytes, {label: address}). One instruction or `label:` per line, `#` comments, `.word X`, `.space N`,
    `li r, value`, `la r, label`, `move`, `nop`, `b label`. The writer fills delay slots."""
    items, labels, pc = [], {}, base
    for line in source.splitlines():
        line = line.split('#')[0].strip()
        while True:
            m = re.match(r'(\w+):\s*', line)
            if not m:
                break
            labels[m.group(1)] = pc
            line = line[m.end():]
        if not line:
            continue
        op, _, rest = line.partition(' ')
        args = [a.strip() for a in rest.split(',')] if rest.strip() else []
        if op == '.space':
            n = int(args[0], 0)
            items.append((pc, '.space', n))
            pc += n
            continue
        for sub in _expand(op, args):
            items.append((pc,) + sub)
            pc += 4
    out = bytearray()
    for item in items:
        if item[1] == '.space':
            out += bytes(item[2])
        else:
            out += struct.pack('>I', _encode(item[0], item[1], item[2], labels) & 0xFFFFFFFF)
    return bytes(out), labels


def _expand(op, a):
    if op == 'nop':
        return [('sll', ['zero', 'zero', '0'])]
    if op == 'move':
        return [('daddu', [a[0], a[1], 'zero'])]
    if op == 'b':
        return [('beq', ['zero', 'zero', a[0]])]
    if op in ('li', 'la'):
        return [('lui', [a[0], '%hi(' + a[1] + ')']), ('addiu', [a[0], a[0], '%lo(' + a[1] + ')'])]
    return [(op, a)]


def _value(t, labels):
    m = re.match(r'%(hi|lo)\((.*)\)$', t)
    if m:
        v = _value(m.group(2), labels)
        return ((v + 0x8000) >> 16) & 0xFFFF if m.group(1) == 'hi' else ((v & 0xFFFF) ^ 0x8000) - 0x8000
    if t in labels:
        return labels[t]
    m = re.match(r'(\w+)([+-]\w+)$', t)
    if m and m.group(1) in labels:
        return labels[m.group(1)] + int(m.group(2), 0)
    return int(t, 0)


def _encode(pc, op, a, labels):
    def r(t):
        return REGS[t.lstrip('$')]

    def f(t):
        return int(t.lstrip('$f'))

    def v(t):
        return _value(t, labels)
    if op == '.word':
        return v(a[0])
    w, form = ROWS[op].match, ROWS[op].form
    if form == 'd,s,t':
        return w | r(a[0]) << 11 | r(a[1]) << 21 | r(a[2]) << 16
    if form == 'd,t,sa':
        return w | r(a[0]) << 11 | r(a[1]) << 16 | v(a[2]) << 6
    if form == 'd,t,s':
        return w | r(a[0]) << 11 | r(a[1]) << 16 | r(a[2]) << 21
    if form in ('t,s,imm', 't,s,uimm'):
        return w | r(a[0]) << 16 | r(a[1]) << 21 | v(a[2]) & 0xFFFF
    if form == 't,uimm':
        return w | r(a[0]) << 16 | v(a[1]) & 0xFFFF
    if form in ('load', 'loadpart', 'store', 'store,flag', 'fload', 'fstore', 'cache'):
        off, base = re.match(r'(.*)\((\$?\w+)\)$', a[1]).groups()
        first = v(a[0]) if form == 'cache' else f(a[0]) if form in ('fload', 'fstore') else r(a[0])
        return w | first << 16 | r(base) << 21 | v(off or '0') & 0xFFFF
    if form in ('s,t,rel', 's,rel', 's,rel,link', 'bc1'):
        off = (v(a[-1]) - pc - 4) >> 2 & 0xFFFF
        return w | off | (r(a[0]) << 21 if form != 'bc1' else 0) | (r(a[1]) << 16 if form == 's,t,rel' else 0)
    if form in ('target', 'target,link'):
        return w | (v(a[0]) >> 2 & 0x3FFFFFF)
    if form in ('jr', 's'):
        return w | r(a[0]) << 21
    if form == 'jalr':
        return w | r(a[0]) << 11 | r(a[1]) << 21
    if form == 's,t':
        return w | r(a[0]) << 21 | r(a[1]) << 16
    if form == 'd':
        return w | r(a[0]) << 11
    if form == 's,imm':
        return w | r(a[0]) << 21 | v(a[1]) & 0xFFFF
    if form in ('mfc', 'mtc'):
        return w | r(a[0]) << 16 | v(a[1]) << 11
    if form in ('mfc1', 'mtc1'):
        return w | r(a[0]) << 16 | f(a[1]) << 11
    if form == 'fd,fs,ft':
        return w | f(a[0]) << 6 | f(a[1]) << 11 | f(a[2]) << 16
    if form == 'fd,fs':
        return w | f(a[0]) << 6 | f(a[1]) << 11
    if form == 'fs,ft':
        return w | f(a[0]) << 11 | f(a[1]) << 16
    return w


def cartridge(parts, entry, size=0x4000, title='RECOMPARCH TEST', game_id='NRTE'):
    """A big-endian cartridge file. parts: [(place in the file, bytes)]. Its first loader is left empty: the tests
    start at the entry themselves."""
    data = bytearray(max([size] + [at + len(b) for at, b in parts]))
    struct.pack_into('>II', data, 0, 0x80371240, 0xF)
    struct.pack_into('>I', data, 8, entry)
    data[0x20:0x34] = title.encode('ascii').ljust(20)[:20]
    data[0x3B:0x3F] = game_id.encode('ascii')
    for at, b in parts:
        data[at:at + len(b)] = b
    return bytes(data)
