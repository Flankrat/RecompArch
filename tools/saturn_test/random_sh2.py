# SPDX-License-Identifier: GPL-3.0-or-later
"""Random SH-2 programs for the Saturn, to compare compiled code with the interpreter (tools/tests/test_saturn_sh2.py).

  python tools/saturn_test/random_sh2.py SEED FILE

Both processors run functions full of random instructions: arithmetic, multiplications, loads and stores of every kind on
cached and uncached memory, video and sound memory and the processors' own registers, loops, branches with delay slots,
calls through registers. A timer interrupts them all the time, they interrupt each other, and functions change
instructions of other functions. FILE is plain code for 0x06004000.
"""
import os
import random
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from superh import isa  # noqa: E402

BASE = 0x06004000
ROWS = {r.name: r for r in isa.ROWS if isa.SH2 in r.archs}
# arithmetic on R0-R7 only: R8-R13 point at memory, R14 counts loops, R15 is the stack
PLAIN = [r for r in ROWS.values() if r.flow == isa.SEQ and not r.flags & {'mem', 'sr', 'pcrel'} and 'GBR' not in r.name and 'VBR' not in r.name
         and 'PR' not in r.name]
MEMORY = [r for r in ROWS.values() if r.flow == isa.SEQ and 'mem' in r.flags and 'pcrel' not in r.flags and 'sr' not in r.flags
          and 'VBR' not in r.name and 'PR' not in r.name and '@Rn+,GBR' not in r.name]


def encode(row, n=0, m=0, i=0, d=0):
    word = row.value
    for letter, v in (('n', n), ('m', m), ('i', i), ('d', d)):
        places = [k for k, c in enumerate(row.pattern) if c == letter]
        for k, place in enumerate(reversed(places)):
            word |= (v >> k & 1) << (15 - place)
    return word


class Asm:
    def __init__(self, base):
        self.base, self.words, self.pool, self.labels, self.fixes = base, [], [], {}, []

    @property
    def pc(self):
        return self.base + len(self.words) * 2

    def op(self, name, **f):
        self.words.append(encode(ROWS[name], **f))

    def const(self, n, value):
        """mov.l from a pool, value a number or a label."""
        self.pool.append((len(self.words), value))
        self.words.append(0xD000 | n << 8)

    def branch(self, name, label):
        self.fixes.append((len(self.words), name, label))
        self.words.append(0)

    def label(self, name):
        self.labels[name] = self.pc

    def flush(self):
        """The literal pool, here (nothing may run into it)."""
        if len(self.words) % 2:
            self.words.append(0x0009)
        for at, value in self.pool:
            here = self.base + at * 2
            disp = (self.pc - (here + 4 & ~3)) // 4
            assert 0 <= disp < 256, disp
            self.words[at] |= disp
            self.fixes.append((len(self.words), None, value))
            self.words += [0, 0]
        self.pool = []

    def data(self):
        for at, name, label in self.fixes:
            v = self.labels[label] if isinstance(label, str) else label
            if name is None:
                self.words[at], self.words[at + 1] = v >> 16 & 0xFFFF, v & 0xFFFF
                continue
            row = ROWS[name]
            disp = (v - (self.base + at * 2 + 4)) // 2
            bits = row.pattern.count('d')
            assert -(1 << bits - 1) <= disp < 1 << bits - 1, (name, disp)
            self.words[at] = encode(row, d=disp & (1 << bits) - 1)
        return b''.join(w.to_bytes(2, 'big') for w in self.words)


def pointers(rng, second):
    """Where R8-R13 may point: (address, only for reading, only bytes, only longs)."""
    own = 0x8000 if second else 0
    ram = [0x06030000 + own, 0x26030000 + own, 0x00280000 + own, 0x20280000 + own, 0x06040000, 0x26040000, 0x00290000]
    odd = [0x25C10000 + own, 0x25E10000 + own, 0x25A20000 + own, 0xC0000000, 0x25C10000]
    return [rng.choice(ram) + rng.randrange(0x40, 0x400) * 4 for _ in range(5)] + [rng.choice(ram + odd) + rng.randrange(0x40, 0xF0) * 4]


def random_op(rng, a, slot=False):
    """One random instruction."""
    kind = rng.random()
    if kind < .55:
        r = rng.choice(PLAIN)
        a.words.append(encode(r, rng.randrange(8), rng.randrange(16 if 'n' in r.pattern else 8), rng.randrange(256), rng.randrange(16)))
        return
    r = rng.choice(MEMORY)
    text = r.name
    size = 4 if '.l' in text else 2 if '.w' in text else 1
    p, q, v = rng.randrange(8, 14), rng.randrange(8, 14), rng.randrange(8)
    if '(R0,' in text:
        if slot:
            a.words.append(0x0009)
            return
        a.op('mov #imm,Rn', n=0, i=rng.randrange(0, 128 // size) * size)
        if 'GBR' in text:
            a.words.append(encode(r, i=rng.randrange(256)))
            return
    if text.startswith('mac.'):
        a.words.append(encode(r, n=p, m=q))
        return
    if 'GBR)' in text:
        a.words.append(encode(r, d=rng.randrange(32)))
        return
    to_memory = text.split(',')[-1].startswith('@') or ',@' in text
    n, m = (p, v) if to_memory else (v, p)
    if r.pattern.startswith('10000') and to_memory:             # R0,@(disp,Rn)
        n = p
    if text.startswith(('sts.l', 'stc.l', 'lds.l', 'ldc.l', 'tas')):
        n = p
    a.words.append(encode(r, n=n, m=m, d=rng.randrange(16)))


def function(rng, a, name, others, second):
    """A random function: leaf work, a loop, and maybe calls to `others`."""
    a.label(name)
    a.op('sts.l PR,@-Rn', n=15)
    a.op('mov.l Rm,@-Rn', n=15, m=14)
    for r, where in zip(range(8, 14), pointers(rng, second)):
        if rng.random() < .8:
            a.const(r, where)
    if rng.random() < .5:
        a.const(1, 0x26038000 if second else 0x06030800)
        a.op('ldc Rn,GBR', n=1)
    labels = 0
    loop = rng.random() < .7
    if loop:
        a.op('mov #imm,Rn', n=14, i=rng.randrange(1, 12))
        a.label(f'{name}_loop')
    for _ in range(rng.randrange(1, 5)):
        for _ in range(rng.randrange(1, 9)):
            random_op(rng, a)
        what = rng.random()
        labels += 1
        there = f'{name}_{labels}'
        if what < .5:                                          # over some instructions, or not
            branch = rng.choice(['bt label', 'bf label', 'bt/s label', 'bf/s label', 'bra label'])
            a.branch(branch, there)
            if branch not in ('bt label', 'bf label'):
                random_op(rng, a, True)
            for _ in range(rng.randrange(1, 6)):
                random_op(rng, a)
            a.label(there)
        elif what < .7 and others:
            a.const(2, rng.choice(others))
            a.op('jsr @Rm', m=2)
            random_op(rng, a, True)
        elif what < .8:                                        # a longer look at the timer or the divider
            a.const(3, rng.choice([0xFFFFFE12, 0xFFFFFF14, 0xFFFFFF00, 0xFFFFFE92, 0xFFFFFEE2]))
            a.op(rng.choice(['mov.b @Rm,Rn', 'mov.w @Rm,Rn']), n=4, m=3)
        elif what < .85:                                       # a division
            a.const(3, 0xFFFFFF00)
            a.op('mov.l Rm,@Rn', n=3, m=5)
            a.op('mov.l Rm,@(disp,Rn)', n=3, m=6, d=1)
            random_op(rng, a)
            a.op('mov.l @(disp,Rm),Rn', n=7, m=3, d=1)
        elif what < .9:                                        # an interrupt for the other processor
            a.const(3, 0x21000000 if second else 0x21800000)
            a.op('mov.w Rm,@Rn', n=3, m=3)
        elif what < .95:                                       # new code: another `mov #imm,R4` for the patched function
            a.const(3, 'patch')
            a.op('mov #imm,Rn', n=4, i=0xE4 if rng.random() < .8 else 0x74)
            a.op('shll8 Rn', n=4)
            a.op('add #imm,Rn', n=4, i=rng.randrange(0, 4))
            a.op('mov.w Rm,@Rn', n=3, m=4)
        else:                                                  # interrupts off and on
            a.op('stc SR,Rn', n=5)
            a.op('mov #imm,Rn', n=6, i=0xF0)
            a.op('extu.b Rm,Rn', n=6, m=6)
            a.op('ldc Rn,SR', n=6)
            random_op(rng, a)
            a.op('ldc Rn,SR', n=5)
    if loop:
        a.op('dt Rn', n=14)
        if a.pc - a.labels[f'{name}_loop'] < 230:
            a.branch(rng.choice(['bf label', 'bf/s label']), f'{name}_loop')
            random_op(rng, a, True)
    a.op('mov.l @Rm+,Rn', n=14, m=15)
    a.op('lds.l @Rn+,PR', n=15)
    a.op('rts')
    random_op(rng, a, True)
    a.flush()


def program(seed):
    rng = random.Random(seed)
    a = Asm(BASE)
    for second in (False, True):
        who = 'second' if second else 'first'
        a.label(who)
        a.const(15, 0x06001F00 if second else 0x06003F00)
        a.const(0, 'vectors')
        a.op('ldc Rn,VBR', n=0)
        a.op('mov #imm,Rn', n=0, i=0x11)
        a.const(1, 0xFFFFFE92)
        if rng.random() < .8:
            a.op('mov.b Rm,@Rn', n=1, m=0)                     # the cache on
        # its own timer: a match every so often interrupts (level 14); the other processor's signal too
        a.const(1, 0xFFFFFE60)
        a.const(0, 0x0E00)
        a.op('mov.w R0,@(disp,Rn)', n=1, d=0)
        a.const(1, 0xFFFFFE66)                                 # vectors 64 and 65
        a.const(0, 0x4041)
        a.op('mov.w R0,@(disp,Rn)', n=1, d=0)
        a.const(1, 0xFFFFFE10)
        for reg, value in ((4, 0), (5, rng.randrange(40, 200)), (1, 1), (0, 0x88)):
            a.op('mov #imm,Rn', n=0, i=value & 0x7F if reg != 0 else 0x88)
            a.op('mov.b R0,@(disp,Rn)', n=1, d=reg)
        if not second:
            a.const(1, 0x26000250)
            a.const(0, 'second')
            a.op('mov.l Rm,@Rn', n=1, m=0)
            a.const(1, 0x20100063)
            a.op('mov #imm,Rn', n=0, i=1)
            a.op('mov.b Rm,@Rn', n=1, m=0)
            a.const(1, 0x2010001F)
            a.op('mov #imm,Rn', n=0, i=2)
            a.op('mov.b Rm,@Rn', n=1, m=0)
        a.op('mov #imm,Rn', n=0, i=0)
        a.op('ldc Rn,SR', n=0)
        a.branch('bra label', who + '_top')
        a.op('nop')
        a.flush()
        names = [f'{who}_f{k}' for k in range(rng.randrange(6, 12))]
        for k, name in enumerate(names):
            function(rng, a, name, names[k + 1:] + ['patched'], second)
        a.label(who + '_top')
        for name in names:
            a.const(2, name)
            a.op('jsr @Rm', m=2)
            a.op('nop')
        a.branch('bra label', who + '_top')
        a.op('nop')
        a.flush()
    a.label('patched')                                         # (the word that changes lies behind the two that are compared
    a.op('xor Rm,Rn', n=7, m=6)                                # with the pipeline on entering: only a reported write shows)
    a.op('extu.b Rm,Rn', n=6, m=6)
    a.op('add Rm,Rn', n=5, m=7)
    a.label('patch')
    a.op('mov #imm,Rn', n=4, i=1)
    a.op('add Rm,Rn', n=5, m=4)
    a.op('rts')
    a.op('xor Rm,Rn', n=6, m=5)
    a.label('handler')                                         # clears the timer's flags, counts
    a.op('mov.l Rm,@-Rn', n=15, m=0)
    a.op('mov.l Rm,@-Rn', n=15, m=1)
    a.const(1, 0xFFFFFE10)
    a.op('mov.b @(disp,Rm),R0', m=1, d=1)
    a.op('mov #imm,Rn', n=0, i=1)
    a.op('mov.b R0,@(disp,Rn)', n=1, d=1)
    a.op('mov.b @(disp,Rm),R0', m=1, d=9)
    a.const(1, 0x2603F000)
    a.op('mov.l @Rm,Rn', n=0, m=1)
    a.op('add #imm,Rn', n=0, i=1)
    a.op('mov.l Rm,@Rn', n=1, m=0)
    a.op('mov.l @Rm+,Rn', n=1, m=15)
    a.op('mov.l @Rm+,Rn', n=0, m=15)
    a.op('rte')
    a.op('nop')
    a.flush()
    a.label('fault')                                           # an address error or illegal instruction: on with the next
    a.op('rte')
    a.op('nop')
    a.label('vectors')
    for k in range(128):
        a.fixes.append((len(a.words), None, 'handler' if k >= 64 else 'fault'))
        a.words += [0, 0]
    return a.data()


def program_file(seed):
    """The same as an ELF file, as the hub takes programs: one part, at 06004000, where it starts"""
    code = program(seed)
    head = b'\x7fELF\x01\x02\x01' + bytes(9) + struct.pack('>HHIIIIIHHHHHH', 2, 42, 1, 0x06004000, 52, 0, 0, 52, 32, 1, 0, 0, 0)
    return head + struct.pack('>8I', 1, 84, 0x06004000, 0x06004000, len(code), len(code), 7, 4) + code


if __name__ == '__main__':
    with open(sys.argv[2], 'wb') as f:
        f.write(program(int(sys.argv[1], 0)))
