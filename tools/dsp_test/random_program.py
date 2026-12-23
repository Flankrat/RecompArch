# SPDX-License-Identifier: GPL-3.0-or-later
"""random_program.py: writes random DSP programs (GameCube/Wii audio DSP machine words, big-endian) made
only from the instruction set's encodings, for testing the DSP recompiler without any game's code.

  python random_program.py --repo <RecompArch checkout> --seed N --words N --out prog.bin [--mix | --edge]
  python random_program.py -h

A program has the DSP's exception vectors, handlers that return, and functions of random arithmetic,
loads and stores (data memory, and the accelerator's sample registers), counted loops (nested),
conditional jumps, skips and returns, calls through registers and a mailbox-polling idle loop.
--mix: instead, a hand-written program of the loops a sound mixer is made of (volume, mix, resample,
sample decoding through the accelerator, buffer clear and copy), for speed measurements.
--edge: instead, the status bits' border cases that random operands rarely reach: arithmetic, compares
and tests with equal or zero operands (subtracting zero, a result equal to the first operand, a zero
product), each followed by a store of the status register and conditions that depend on it.
"""
import argparse, os, random, struct, sys

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('--repo', required=True)
ap.add_argument('--seed', type=int, default=1)
ap.add_argument('--words', type=int, default=1200)
ap.add_argument('--mix', action='store_true')
ap.add_argument('--edge', action='store_true')
ap.add_argument('--out', required=True)
A = ap.parse_args()
sys.path.insert(0, os.path.join(A.repo, 'tools'))
import dsp_recomp as D
ops, ext, tmpl = D.load_tables()
R = random.Random(A.seed)
code = []


def w(*xs):
    code.extend(x & 0xFFFF for x in xs)


NOJ = {'call', 'callr', 'ifcc', 'jcc', 'jmprcc', 'ret', 'rti', 'halt', 'loop', 'loopi', 'bloop', 'bloopi', 'nop',
       'srs', 'srsh', 'sr', 'si', 'lrs', 'lr', 'ilrr', 'ilrrd', 'ilrri', 'ilrrn'}
REGW = {'mrr', 'lri', 'lrr', 'lrrd', 'lrri', 'lrrn', 'srr', 'srrd', 'srri', 'srrn'}


def simple():
    """one random instruction that neither jumps nor touches a hardware register by address"""
    while True:
        # (extended arithmetic most of the time, as mixers use it)
        x = R.getrandbits(16) if R.random() < 0.35 else (R.randrange(0x3000, 0x10000))
        op, e, size = D.decode(x, ops, ext, tmpl)
        if op in NOJ or op == 'nop':
            continue
        if op in REGW:
            regs = [x & 0x1f]
            if op == 'mrr':
                regs.append((x >> 5) & 0x1f)
            # (not the stacks, the pc comes from them; not the address, wrap and config registers,
            # so that accesses mostly stay in data memory; SR now and then)
            if op in ('mrr',):
                bad = regs[1] <= 0x0f or regs[1] == 0x12 or 0x0c <= regs[0] <= 0x0f
            else:
                bad = 0x0c <= regs[0] <= 0x0f or regs[0] <= 0x0f and not op.startswith('sr') or regs[0] == 0x12
            if bad or (0x13 in regs and R.random() < 0.7):
                continue
        w(x)
        if size == 2:
            w(R.getrandbits(16))
        return


def dram(x=None):
    a = R.randrange(0x40, 0xF00) if x is None else x
    k = R.random()
    r = R.choice([0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x13, 0x10, 0x11, 0x14, 0x15, 0x16, 0x17])
    if k < 0.4:
        w(0x00C0 | r, a)
    elif k < 0.8:
        w(0x00E0 | r, a)
    elif k < 0.9:
        w(0x1600 | R.randrange(0x40, 0x7f), R.getrandbits(16))      # SI into data memory
    else:
        w(0x2000 | R.randrange(8) << 8 | R.randrange(0x20, 0x80))   # LRS


def address():
    r = R.randrange(4)
    if R.random() < 0.03:
        w(0x0080 | r, R.choice([0xFFD3, 0xFFDD, 0xFFDA, 0xFFA0, 0x1000]))   # a register or coefficient by pointer
        w(0x0080 | 8 | r, 0xFFFF)
        w(0x1800 | r << 5 | 0x18)       # LRR
    w(0x0080 | r, R.randrange(0x80, 0xE00))
    if R.random() < 0.3:
        w(0x0084 | r, R.choice([1, 2, 0xFFFF, 0xFFFE, 32, 0xFFE0, R.getrandbits(16) & 0xFF]))
    w(0x0088 | r, R.choice([0xFFFF, 0xFFFF, 0xFFFF, 0x1F, 0x3F, 0x7, 0]))


def accel():
    k = R.random()
    if k < 0.45:
        w(0x00C0 | R.choice([0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1e, 0x1f]), R.choice([0xFFDD, 0xFFDD, 0xFFD3]))
    elif k < 0.75:
        # start / end / current close together so that ends (exceptions) happen
        s = R.randrange(0, 0x40)
        w(0x16D1, R.choice([0x0, 0x0A, 0x19, 0x5]))            # format
        w(0x16D4, 0, 0x16D5, s, 0x16D6, 0, 0x16D7, s + R.randrange(3, 60), 0x16D8, 0, 0x16D9, s)
        w(0x16DA, R.randrange(0, 0x80), 0x16DB, 0, 0x16DC, 0, 0x16DE, R.getrandbits(16))
    elif k < 0.85:
        w(0x16DC, R.getrandbits(8))                            # YN2: resumes a stopped stream
    elif k < 0.95:
        # a small DMA from main memory into data memory
        w(0x16CE, R.randrange(0x10), 0x16CF, R.getrandbits(16) & 0xFFE0, 0x16CD, R.randrange(0x100, 0xC00), 0x16C9, 0,
          0x16CB, R.randrange(1, 0x20) * 2)
    else:
        w(0x16FC, 0x8000 | R.getrandbits(8), 0x16FD, R.getrandbits(16), 0x16FB, R.choice([0, 1]))


def body(depth, n):
    for _ in range(n):
        if R.random() < 0.08:
            # a product, one of its parts written, the product read
            w(0x9000 | R.randrange(2) << 11, 0x0094 | R.randrange(4), R.getrandbits(16), 0x6E00 | R.randrange(2) << 8)
        if R.random() < 0.04:
            w(0x16FC, 0x8000 | R.getrandbits(8), 0x16FD, R.getrandbits(16))    # a mail to the CPU
        k = R.random()
        if k < 0.66:
            for _ in range(R.randrange(1, 6)):
                simple()
        elif k < 0.76:
            dram()
        elif k < 0.80:
            address()
        elif k < 0.83:
            accel()
        elif k < 0.88 and depth < 3:
            cnt = R.randrange(1, 9) if R.random() < 0.95 else 0
            at = len(code)
            if R.random() < 0.7:
                w(0x1100 | cnt, 0)
            else:
                w(0x0080 | 0x18, cnt, 0x0060 | 0x18, 0)
                at += 2
            body(depth + 1, R.randrange(1, 4))
            simple1()
            code[at + 1] = len(code) - 1
        elif k < 0.89:
            # exceptions off, a sample read up to its end (one stays pending), then on again in the
            # middle of a straight run: it is taken right there
            w(0x1203, 0x16D1, 0, 0x16D4, 0, 0x16D5, 2, 0x16D6, 0, 0x16D7, 6, 0x16D8, 0, 0x16D9, 2, 0x16DC, 0)
            w(0x1008, 0x00C0 | 0x1e, 0xFFDD) if R.random() < 0.1 else w(*[0x00DE, 0xFFDD] * 7)
            simple()
            simple()
            w(0x1303) if R.random() < 0.7 else w(0x009E, 0x2200, 0x1C00 | 0x13 << 5 | 0x1E)   # SBSET, or MRR $sr, $ac0.m
            simple()
            simple()
        elif k < 0.90:
            w(0x1000 | R.randrange(0, 12))
            simple1()
        elif k < 0.955:
            cc = R.randrange(16)
            w(0x0290 | cc)
            at = len(code)
            w(0)
            for _ in range(R.randrange(1, 4)):
                simple()
            code[at] = len(code)
        elif k < 0.98:
            w(0x0270 | R.randrange(16))
            simple()
        elif k < 0.99:
            w(0x1200 | R.randrange(8) if R.random() < 0.5 else 0x1300 | R.randrange(8))
        else:
            w(0x8A00 | R.randrange(6) << 8)
    if R.random() < 0.3:
        w(0x02D0 | R.randrange(15))


def simple1():
    """one one-word instruction (a loop's last)"""
    n = len(code)
    while True:
        simple()
        if len(code) == n + 1:
            return
        del code[n:]


def random_program():
    w(*[0] * 16)
    handlers = []
    for k in range(3):
        handlers.append(len(code))
        for _ in range(k):
            simple1()
        if k:
            w(0x16DC, 0x0010)      # YN2: reading goes on
        w(0x02FF)
    for v in range(1, 8):
        code[2 * v:2 * v + 2] = [0x029F, handlers[v % 3]]
    # the main loop first, so that a program loaded without its end still runs: its calls are filled in below
    main = len(code)
    code[0:2] = [0x029F, main]
    w(0x0092, 0x00FF, 0x1303)              # CR, exceptions on (SBSET)
    for r in range(4):
        w(0x0080 | r, 0x100 * (r + 1), 0x0088 | r, 0xFFFF)
    again, calls = len(code), []
    for k in range(18):
        address()
        if R.random() < 0.8:
            w(0x02BF, 0)
            calls.append(len(code) - 1)
        else:
            w(0x0080 | 1, 0, 0x1700 | 1 << 5 | 0x1F, 0x0081, 0x300)   # CALLR $ar1
            calls.append(len(code) - 4)
    # the mailbox loop (idle): goes on when a mail is there, then takes it
    w(0x0092, 0x00FF)
    p = len(code)
    w(0x26FE, 0x02C0, 0x8000, 0x029C, p)
    w(0x26FF, 0x029F, again)
    funcs = []
    while len(code) < A.words - 60:
        funcs.append(len(code))
        body(0, R.randrange(3, 14))
        w(0x02DF)
    for c in calls:
        code[c] = R.choice(funcs)


def mix_program():
    """the loops of a mixer; each function runs 32 or 96 samples as a sound frame's part"""
    w(*[0] * 16)
    h = len(code)
    w(0x16DC, 0x0000, 0x02FF)              # the sample end: go on
    for v in range(1, 8):
        code[2 * v:2 * v + 2] = [0x029F, h]
    f = {}
    # volume envelope times samples into a buffer: ax1.h = volume, ar0 in, ar3 out
    f['volume'] = len(code)
    w(0x0080, 0x0400, 0x0083, 0x0500, 0x009B, 0x7000, 0x8A00, 0x8B00 | 0)
    w(0x1950 & 0 | 0x1918 | 0 << 5)        # LRRI $ax0.l? (primes the first sample) from ar0
    w(0x1130, len(code) + 2 + 3)
    w(0x1900 | 0x1A)                        # LRRI $ax0.h, @$ar0
    w(0xB800)                               # MULX $ax0.h, $ax1.h
    w(0x6E00)                               # MOVP $ac0
    w(0x1B60 | 0x1E)                        # SRRI @$ar3, $ac0.m
    w(0x02DF)
    # mix: out(32 bit, two words) += (sample * volume); volume += delta
    f['mix'] = len(code)
    w(0x0080, 0x0500, 0x0081, 0x0600, 0x0082, 0x0600, 0x009B, 0x5000, 0x009A, 0x0010, 0x8900, 0x8100)
    w(0x1160, len(code) + 2 + 8)
    w(0x191A)                               # LRRI $ax0.h, @$ar0
    w(0xB000 | 0x0800)                      # MULX $ax0.h, $ax1.h
    w(0x193E)                               # LRRI $ac0.m, @$ar1
    w(0x193C)                               # LRRI $ac0.l, @$ar1
    w(0x4E00)                               # ADDP $ac0
    w(0x1B5E)                               # SRRI @$ar2, $ac0.m
    w(0x1B5C)                               # SRRI @$ar2, $ac0.l
    w(0x7900)                               # DECM-like arithmetic on $ac1
    w(0x4C00 & 0 | 0xB100)                  # TST $ac0
    w(0x02DF)
    # mac: a 4-tap resampler's inner loop, LD with two pointers and MADDX
    f['fir'] = len(code)
    w(0x0080, 0x0700, 0x0083, 0x0A00, 0x0081, 0x0800, 0x0087, 0x0001)
    w(0x1160, len(code) + 2 + 6)
    w(0x8100 | 0xC0)                        # CLR $ac0 : LD
    w(0xB000 | 0xC0)                        # MULX : LD
    w(0xE000 | 0xC0)                        # MADDX : LD
    w(0xE000 | 0xC0)                        # MADDX : LD
    w(0xE000)                               # MADDX
    w(0x6E00)                               # MOVP $ac0
    w(0x1B3E)                               # SRRI @$ar1, $ac0.m
    w(0x02DF)
    # decode: 32 samples through the accelerator into a buffer
    f['decode'] = len(code)
    w(0x0083, 0x0400, 0x0092, 0x00FF)
    w(0x1120, len(code) + 2 + 1)
    w(0x26DD)                               # LRS $ac0.m, @ACDSAMP
    w(0x1B7E)                               # SRRI @$ar3, $ac0.m
    w(0x02DF)
    # clear and copy
    f['clear'] = len(code)
    w(0x0080, 0x0600, 0x8100, 0x10C0, 0x1B1E, 0x02DF)
    f['copy'] = len(code)
    w(0x0080, 0x0600, 0x0083, 0x0B00, 0x1160, len(code) + 6 + 1, 0x191E, 0x1B7E, 0x02DF)
    main = len(code)
    code[0:2] = [0x029F, main]
    w(0x0092, 0x00FF, 0x8F00, 0x1303)
    for r in range(4):
        w(0x0088 | r, 0xFFFF)
    w(0x16D1, 0x0000, 0x16D4, 0, 0x16D5, 2, 0x16D6, 0, 0x16D7, 0x3FFE, 0x16D8, 0, 0x16D9, 2, 0x16DA, 0x10)
    p = len(code)
    w(0x26FE, 0x02C0, 0x8000, 0x029C, p, 0x26FF)
    w(0x1118, 0)                            # 24 voices
    at = len(code) - 1
    for n in ('decode', 'volume', 'fir', 'mix', 'mix', 'mix'):
        w(0x02BF, f[n])
    w(0x0000 | 0x8100)
    code[at] = len(code) - 1
    w(0x02BF, f['copy'], 0x02BF, f['clear'])
    w(0x16FC, 0xDCD1, 0x16FD, 1, 0x029F, p)


# (instructions whose carry and overflow bits have border cases: a result equal to the first
# operand, or zero; random programs rarely give two equal operands)
EDGE_OPS = {'sub', 'subr', 'subax', 'subp', 'cmp', 'cmpaxh', 'cmpi', 'cmpis', 'dec', 'decm', 'neg', 'abs',
            'add', 'addr', 'addax', 'addaxl', 'addi', 'addis', 'addp', 'addpaxz', 'inc', 'incm',
            'msub', 'msubc', 'msubx', 'madd', 'maddc', 'maddx', 'tst', 'tstaxh', 'tstprod'}
EDGE_VALUES = (0, 0, 0, 1, 0xFFFF, 0x8000, 0x7FFF, 0x0080)


def edge_op():
    """one instruction from EDGE_OPS; its extension part is a NOP half the time"""
    while True:
        x = R.getrandbits(16)
        op, e, size = D.decode(x, ops, ext, tmpl)
        if op not in EDGE_OPS:
            continue
        if x >= 0x3000 and R.random() < 0.5:
            x &= 0xFF00
            op, e, size = D.decode(x, ops, ext, tmpl)
        return x, size


def edge_case():
    """operands that are equal or zero, one instruction from EDGE_OPS, then its status bits made visible"""
    v = [R.choice(EDGE_VALUES) if R.random() < 0.7 else R.getrandbits(16) for _ in range(3)]
    # the two accumulators: middle word first (in 40-bit mode it sign-extends and clears the low word),
    # then high and low; ac1 equal to ac0, or zero, or the high and low swapped
    k = R.random()
    v1 = v if k < 0.6 else [0, 0, 0] if k < 0.8 else [v[0], v[2], v[1]]
    for r, (m, h, low) in ((0, v), (1, v1)):
        w(0x0080 | 0x1E | r, m, 0x0080 | 0x10 | r, h & 0xFF if h not in (0xFFFF, 0x8000) else 0xFF, 0x0080 | 0x1C | r, low)
    # ax0 and ax1: the accumulator's middle and low word, or zero
    for r in range(2):
        z = R.random() < 0.4
        w(0x0080 | 0x1A | r, 0 if z else v[0], 0x0080 | 0x18 | r, 0 if z else v[2])
    if R.random() < 0.5:
        w(0x8400)                                                  # CLRP: the product is zero
    elif R.random() < 0.5:
        w(0x0080 | 0x18, 0, 0xA000)                                # MULX $ax0.l, $ax1.l of zero
    x, size = edge_op()
    w(x)
    if size == 2:
        w(R.choice([v[0], 0, 0, 0xFFFF]))                          # (CMPI, ADDI: an equal or zero immediate)
    # the status register into data memory, and a condition that hangs on it
    w(0x00E0 | 0x13, R.randrange(0x40, 0xF00))
    w(0x0270 | R.randrange(16), 0x7400 | R.randrange(2) << 8)      # IFcc; INCM
    w(0x0270 | R.randrange(16), 0x7800 | R.randrange(2) << 8)      # IFcc; DECM


def edge_program():
    """functions of edge_case(), called from a main loop like random_program's"""
    w(*[0] * 16)
    h = len(code)
    w(0x02FF)
    for v in range(1, 8):
        code[2 * v:2 * v + 2] = [0x029F, h]
    main = len(code)
    code[0:2] = [0x029F, main]
    w(0x0092, 0x00FF)
    for r in range(4):
        w(0x0080 | r, 0x100 * (r + 1), 0x0088 | r, 0xFFFF)
    again, calls = len(code), []
    for k in range(12):
        w(R.choice([0x8E00, 0x8F00]))                              # 16- or 40-bit mode
        w(0x02BF, 0)
        calls.append(len(code) - 1)
    w(0x0092, 0x00FF)
    p = len(code)
    w(0x26FE, 0x02C0, 0x8000, 0x029C, p)
    w(0x26FF, 0x029F, again)
    funcs = []
    while len(code) < A.words - 60:
        funcs.append(len(code))
        for _ in range(R.randrange(2, 6)):
            edge_case()
        w(0x02DF)
    for c in calls:
        code[c] = R.choice(funcs)


mix_program() if A.mix else edge_program() if A.edge else random_program()
assert len(code) < 0x1000
open(A.out, 'wb').write(b''.join(struct.pack('>H', x) for x in code))
print(f'{A.out}: {len(code)} words')
