# SPDX-License-Identifier: GPL-3.0-or-later
"""Made-up PICA200 shader programs for tests of tools/n3ds/pica_shader.py: random arithmetic in properly nested
IF, LOOP and CALL scopes, forward jumps, BREAKs, nesting deeper than the shader unit's stacks and CALLs into the
caller's own tail (the "four scopes end together" quirk), and IFs whose ELSE starts where a CALL ends. Nothing of a game: every word comes from a seeded
random number generator, or is one of the small hand-made programs in HAND. build_dvlb() packs words into the SHBIN layout pica_shader.py reads.

  python tools/tests/pica_random.py OUTDIR COUNT [SEED]     write COUNT random .shbin files (r*) and the hand-made ones (h_*)
"""
import os
import random
import struct
import sys

ARITH_RAW = {'add': 0x00, 'dp3': 0x01, 'dp4': 0x02, 'dph': 0x03, 'ex2': 0x05, 'lg2': 0x06, 'mul': 0x08,
             'sge': 0x09, 'slt': 0x0A, 'flr': 0x0B, 'max': 0x0C, 'min': 0x0D, 'rcp': 0x0E, 'rsq': 0x0F,
             'mova': 0x12, 'mov': 0x13, 'dphi': 0x18, 'sgei': 0x1A, 'slti': 0x1B}
INVERTED = {'dphi', 'sgei', 'slti'}
FLOW_RAW = {'break': 0x20, 'nop': 0x21, 'end': 0x22, 'breakc': 0x23, 'call': 0x24, 'callc': 0x25, 'callu': 0x26,
            'ifu': 0x27, 'ifc': 0x28, 'loop': 0x29, 'jmpc': 0x2C, 'jmpu': 0x2D}


def arith(op, dest, src1, src2, idx, desc):
    """Format 1 (or 1i for the inverted ones): 7-bit register in src1 (src2 for 1i), 5-bit in the other."""
    if op in INVERTED:
        return (ARITH_RAW[op] << 26) | (dest << 21) | (idx << 19) | ((src1 & 0x1F) << 14) | ((src2 & 0x7F) << 7) | desc
    return (ARITH_RAW[op] << 26) | (dest << 21) | (idx << 19) | ((src1 & 0x7F) << 12) | ((src2 & 0x1F) << 7) | desc


def cmp(cx, cy, src1, src2, idx, desc):
    """Format 1c: the X comparison's top bit is the opcode's lowest bit (0x2E/0x2F)."""
    return (0x2E << 26) | (cx << 24) | (cy << 21) | (idx << 19) | ((src1 & 0x7F) << 12) | ((src2 & 0x1F) << 7) | desc


def mad(inverted, dest, src1, src2, src3, idx, desc):
    """Format 5 (MAD, opcode 0x38-0x3F) or 5i (MADI, 0x30-0x37)."""
    if inverted:
        return (6 << 29) | (dest << 24) | (idx << 22) | ((src1 & 0x1F) << 17) | ((src2 & 0x1F) << 12) | ((src3 & 0x7F) << 5) | (desc & 0x1F)
    return (7 << 29) | (dest << 24) | (idx << 22) | ((src1 & 0x1F) << 17) | ((src2 & 0x7F) << 10) | ((src3 & 0x1F) << 5) | (desc & 0x1F)


def flow(op, dst=0, num=0, refx=0, refy=0, cond=0):
    """Format 2 (conditions on the two flags)."""
    return (FLOW_RAW[op] << 26) | (refx << 25) | (refy << 24) | (cond << 22) | (dst << 10) | num


def uflow(op, uid, dst=0, num=0):
    """Format 3: a bool uniform (CALLU, IFU, JMPU) or an int uniform (LOOP) in bits 22-25."""
    return (FLOW_RAW[op] << 26) | (uid << 22) | (dst << 10) | num


def build_dvlb(code, descs, entries):
    """SHBIN bytes: DVLB header, DVLP (code, descriptors as 8-byte pairs), one DVLE per entry (kind, main, endmain)."""
    n = len(entries)
    dvlp_at = 8 + 4 * n
    dvlp_size = 0x28
    code_off = dvlp_size
    desc_off = code_off + 4 * len(code)
    dvlp = struct.pack('<4sIIIIIIII', b'DVLP', 0x0002, code_off, len(code), desc_off, len(descs), 0, 0, 0)
    dvlp = dvlp.ljust(dvlp_size, b'\0')
    dvlp += b''.join(struct.pack('<I', w) for w in code)
    dvlp += b''.join(struct.pack('<II', d, 0x0000000F) for d in descs)
    dvle_at = dvlp_at + len(dvlp)
    dvles, offsets = b'', []
    for kind, main, endmain in entries:
        offsets.append(dvle_at + len(dvles))
        dvles += struct.pack('<4sHBBII', b'DVLE', 0x1002, kind, 0, main, endmain).ljust(0x40, b'\0')
    head = struct.pack('<4sI', b'DVLB', n) + b''.join(struct.pack('<I', o) for o in offsets)
    return head + dvlp + dvles



# Hand-made programs: name -> words. Descriptor 0 takes all operands as they are and writes all components.
PLAIN = 0xF | 0x1B << 5 | 0x1B << 14 | 0x1B << 23
HAND = {
    # The CALL covers 2..3 and the IF's else is 4: after word 3 both end. The CALL's end moves the address first, but
    # the IF still compares with the word after 3, not with the return address, and wins. (Found by the review of #222.)
    'call_end_is_else': [flow('call', 2, 2), arith('mul', 0x11, 0x20, 0x11, 0, 0), uflow('ifu', 0, 4, 1),
                         arith('add', 0x10, 0x00, 0x10, 0, 0), arith('mul', 0x12, 0x20, 0x10, 0, 0),
                         arith('mov', 0x00, 0x10, 0, 0, 0), flow('end')],
    # Words 3 to 5, behind the subroutine, can't be reached: they may hold anything
    'unreachable_words': [flow('call', 2, 1), flow('end'), arith('add', 0x00, 0x00, 0x01, 0, 0), flow('end'),
                          arith('mul', 0x00, 0x00, 0x01, 0, 0), flow('nop')],
}


class Gen:
    """One random program. code: words; patches are filled in when a scope's size is known."""

    def __init__(self, rnd):
        self.r = rnd
        self.code = []
        self.ndesc = rnd.choice([4, 16, 32, 40, 128])
        self.subs = []              # [(start, length)] once laid out
        self.calls = []             # (position, sub index, kind)
        self.split_ends = []        # subroutine ends that are also an IF's else address
        self.last_calls = []        # positions of CALLs that end a subroutine (to the next one)

    def src7(self):
        r = self.r.random()
        if r < 0.3:
            return self.r.randrange(0x10)           # input
        if r < 0.65:
            return 0x10 + self.r.randrange(0x10)    # temporary
        return 0x20 + self.r.randrange(96)          # float uniform

    def src5(self):
        return self.r.randrange(0x20)

    def desc(self, mad_=False):
        top = 32 if mad_ else 128
        if self.r.random() < 0.05:
            return self.r.randrange(top)            # maybe past the program's table
        return self.r.randrange(min(self.ndesc, top))

    def idx(self):
        return self.r.choice([0, 0, 0, 1, 2, 3])

    def one_arith(self):
        r = self.r
        k = r.random()
        if k < 0.12:
            self.code.append(mad(r.random() < 0.4, r.randrange(32), self.src5(),
                                 self.src7() if r.random() < 0.5 else self.src5(), self.src5(), self.idx(), self.desc(True)))
        elif k < 0.2:
            self.code.append(cmp(r.randrange(6), r.randrange(6), self.src7(), self.src5(), self.idx(), self.desc()))
        elif k < 0.26:
            # MOVA mostly from inputs (the check gives some of them small whole numbers), so offsets mean something
            self.code.append(arith('mova', 0, r.randrange(4) if r.random() < 0.7 else self.src7(), 0, self.idx(), self.desc()))
        else:
            op = r.choice(sorted(set(ARITH_RAW) - {'mova'}))
            if op in INVERTED:
                self.code.append(arith(op, r.randrange(32), self.src5(), self.src7(), self.idx(), self.desc()))
            else:
                self.code.append(arith(op, r.randrange(32), self.src7(), self.src5(), self.idx(), self.desc()))

    def cond(self):
        r = self.r
        return dict(refx=r.randrange(2), refy=r.randrange(2), cond=r.randrange(4))

    def block(self, depth, size, in_loop, sub_level):
        """Appends a block of about `size` instructions; nested scopes go deeper. Returns nothing."""
        r = self.r
        jumps = []                                  # forward jumps to patch at the end of the block
        starts = []
        end = len(self.code) + size
        while len(self.code) < end or not starts:
            starts.append(len(self.code))
            k = r.random()
            room = depth < 10
            if k < 0.08 and room:                   # IF ... ELSE
                at = len(self.code)
                self.code.append(0)
                self.block(depth + 1, r.randrange(1, 6), in_loop, sub_level)
                else_at = len(self.code)
                self.block(depth + 1, r.randrange(1, 4), in_loop, sub_level)
                num = len(self.code) - else_at
                if r.random() < 0.5:
                    self.code[at] = uflow('ifu', r.randrange(16), else_at, num)
                else:
                    self.code[at] = flow('ifc', else_at, num, **self.cond())
            elif k < 0.15 and room:                 # LOOP
                at = len(self.code)
                self.code.append(0)
                self.block(depth + 1, r.randrange(1, 6), True, sub_level)
                self.code[at] = uflow('loop', r.randrange(4), len(self.code) - 1, 0)
            elif k < 0.21 and sub_level < 6:        # CALL a later subroutine
                self.calls.append((len(self.code), sub_level, r.choice(['call', 'callc', 'callu'])))
                self.code.append(0)
            elif k < 0.25:                          # forward jump inside this block
                jumps.append(len(self.code))
                self.code.append(0)
            elif k < 0.28 and in_loop:
                self.code.append(flow('break') if r.random() < 0.3 else flow('breakc', **self.cond()))
            elif k < 0.29:
                self.code.append(flow('nop'))
            else:
                self.one_arith()
        for at in jumps:
            later = [s for s in starts if s > at] or [at + 1]
            dst = r.choice(later)
            if r.random() < 0.5:
                self.code[at] = flow('jmpc', dst, 0, **self.cond())
            else:
                self.code[at] = uflow('jmpu', r.randrange(16), dst, r.randrange(2))

    def tail_calls(self, sub_end):
        """CALLs into the rest of the current subroutine (they end where it ends): runs it twice per CALL."""
        for _ in range(self.r.choice([0, 0, 1, 2, 3, 4])):
            at = len(self.code)
            self.code.append(flow('call', at + 1, 0))
            self.one_arith()
            self.pending_tails.append(at)

    def finish_sub(self, start, end):
        for at in self.pending_tails:               # each tail CALL covers up to the subroutine's end
            self.code[at] = flow('call', at + 1, end - (at + 1))
        self.subs.append((start, end - start))

    def program(self):
        r = self.r
        self.block(0, r.randrange(4, 40), False, 0)
        self.code.append(flow('end'))
        # subroutines, each after the last; a subroutine calls only later ones (no endless recursion)
        nsubs = 1 + max(c[1] for c in self.calls) if self.calls else 0
        nsubs = min(nsubs + r.randrange(5), 7)
        for i in range(nsubs):
            start = len(self.code)
            self.pending_tails = []
            self.tail_calls(None)
            self.block(0, r.randrange(1, 10), False, i + 1)
            if r.random() < 0.25:                   # an IF whose else block lies behind this subroutine's end
                at = len(self.code)
                self.code.append(0)
                self.block(1, r.randrange(1, 4), False, i + 1)
                self.one_arith()                    # (a plain last word, so no inner scope ends there first)
                end = len(self.code)
                for _ in range(r.randrange(1, 4)):
                    self.one_arith()
                num = len(self.code) - end
                self.code[at] = (uflow('ifu', r.randrange(16), end, num) if r.random() < 0.5
                                 else flow('ifc', end, num, **self.cond()))
                self.split_ends.append(end)
                self.finish_sub(start, end)
                continue
            if r.random() < 0.6:                    # last instruction: CALL the next subroutine. A chain of these
                self.last_calls.append(len(self.code))   # ends four scopes at once (the hardware's fourth pop)
                self.code.append(flow('nop'))
            end = len(self.code)
            self.finish_sub(start, end)
        self.code.append(flow('end'))               # behind the last subroutine: a stale return lands here
        for k, at in enumerate(self.last_calls):
            later = [s for s in self.subs if s[0] > at]
            if later:
                self.code[at] = flow('call', later[0][0], later[0][1])
        for at, level, kind in self.calls:
            choices = list(range(level, len(self.subs)))
            if not choices:
                self.code[at] = flow('nop')
                continue
            s, n = self.subs[r.choice(choices)]
            if kind == 'call':
                self.code[at] = flow('call', s, n)
            elif kind == 'callc':
                self.code[at] = flow('callc', s, n, **self.cond())
            else:
                self.code[at] = uflow('callu', r.randrange(16), s, n)
        descs = [r.getrandbits(32) for _ in range(self.ndesc)]
        return self.code, descs


def random_program(seed):
    """-> (code, descs, entries) for one seed."""
    g = Gen(random.Random(seed))
    code, descs = g.program()
    entries = [(0, 0, len(code) - 1)]
    if g.subs and random.Random(seed + 1).random() < 0.3:
        entries.append((0, g.subs[0][0], len(code) - 1))    # a second entry point into the first subroutine
    return code, descs, entries


def main(argv):
    if len(argv) < 2 or argv[0] in ('-h', '--help'):
        print(__doc__)
        return 0
    out, count = argv[0], int(argv[1])
    seed = int(argv[2]) if len(argv) > 2 else 1
    os.makedirs(out, exist_ok=True)
    for i in range(count):
        code, descs, entries = random_program(seed * 100003 + i)
        with open(os.path.join(out, 'r%05d.shbin' % i), 'wb') as fh:
            fh.write(build_dvlb(code, descs, entries))
    for name, code in HAND.items():
        with open(os.path.join(out, 'h_%s.shbin' % name), 'wb') as fh:
            fh.write(build_dvlb(code, [PLAIN], [(0, 0, len(code) - 1)]))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
