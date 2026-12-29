# SPDX-License-Identifier: GPL-3.0-or-later
"""A small PowerPC assembler for tools/x360_test/make_program.py, our own Xbox 360 test program.

Only what that program uses: 32-bit integer code, loads and stores, branches, calls. The instruction
layouts are those of the public PowerPC architecture books; tools/tests/test_x360_program.py compares
them with tools/ppc.py, which takes its table from another source.

  a = Asm(0x82010000)
  with a.function('add_one', leaf=True):
      a.addi(3, 3, 1)
  code = a.finish()

Registers are numbers (3 is r3). A function that isn't a leaf saves the link register and its last
`saves` registers (r31, r30, ...) and has room for the calls it makes; each function is noted with its
length for the program's exception table.
"""
import contextlib


def high(value):
    """The upper half for lis when the lower half is added as a signed number."""
    return ((value + 0x8000) >> 16) & 0xFFFF


def low(value):
    return ((value & 0xFFFF) ^ 0x8000) - 0x8000


class Asm:
    FRAME = 0xE0   # a caller's area: 0x50 for the linkage and eight arguments, then the arguments after them

    def __init__(self, base):
        self.base = base
        self.words = []
        self.labels = {}
        self.fixups = []      # (index, label, 'b', 'bc' or 'address')
        self.functions = []   # (name, start address, instructions, instructions before the body)
        self._unique = 0

    # ---- places
    @property
    def here(self):
        return self.base + 4 * len(self.words)

    def label(self, name=None):
        """Puts a label here (a new name when none is given), and returns it."""
        name = name or self.new_label()
        if name in self.labels:
            raise ValueError(f'label {name} is there twice')
        self.labels[name] = self.here
        return name

    def new_label(self):
        self._unique += 1
        return f'.{self._unique}'

    def emit(self, word):
        self.words.append(word & 0xFFFFFFFF)

    # ---- layouts
    def _d(self, op, rt, ra, imm, signed=True):
        lowest, highest = (-0x8000, 0x7FFF) if signed else (0, 0xFFFF)
        if not lowest <= imm <= highest:
            raise ValueError(f'{imm} does not fit in 16 bits')
        self.emit(op << 26 | rt << 21 | ra << 16 | (imm & 0xFFFF))

    def _x(self, rt, ra, rb, xo):
        self.emit(31 << 26 | rt << 21 | ra << 16 | rb << 11 | xo << 1)

    # ---- numbers
    def addi(self, rt, ra, imm): self._d(14, rt, ra, imm)
    def lis(self, rt, imm): self._d(15, rt, 0, low(imm))
    def mulli(self, rt, ra, imm): self._d(7, rt, ra, imm)
    def ori(self, ra, rs, imm): self._d(24, rs, ra, imm, False)
    def andi(self, ra, rs, imm): self._d(28, rs, ra, imm, False)   # (andi.: sets the condition too)
    def add(self, rt, ra, rb): self._x(rt, ra, rb, 266)
    def sub(self, rt, ra, rb): self._x(rt, rb, ra, 40)             # (subf with its operands as one reads them)
    def mullw(self, rt, ra, rb): self._x(rt, ra, rb, 235)
    def divwu(self, rt, ra, rb): self._x(rt, ra, rb, 459)
    def and_(self, ra, rs, rb): self._x(rs, ra, rb, 28)
    def andc(self, ra, rs, rb): self._x(rs, ra, rb, 60)
    def or_(self, ra, rs, rb): self._x(rs, ra, rb, 444)
    def mr(self, ra, rs): self.or_(ra, rs, rs)
    def srw(self, ra, rs, rb): self._x(rs, ra, rb, 536)
    def srawi(self, ra, rs, bits): self._x(rs, ra, bits, 824)

    def rlwinm(self, ra, rs, sh, mb, me):
        self.emit(21 << 26 | rs << 21 | ra << 16 | sh << 11 | mb << 6 | me << 1)

    def slwi(self, ra, rs, bits): self.rlwinm(ra, rs, bits, 0, 31 - bits)
    def srwi(self, ra, rs, bits): self.rlwinm(ra, rs, 32 - bits, bits, 31)

    def li(self, rt, value):
        """Any 32-bit number, in one or two instructions."""
        value = ((value & 0xFFFFFFFF) ^ 0x80000000) - 0x80000000
        if -0x8000 <= value <= 0x7FFF:
            self.addi(rt, 0, value)
        else:
            self.lis(rt, value >> 16)
            if value & 0xFFFF:
                self.ori(rt, rt, value & 0xFFFF)

    def address(self, rt, label):
        """rt = the address of a label, also one that comes later"""
        self.fixups.append((len(self.words), label, 'address'))
        self.lis(rt, 0)
        self.ori(rt, rt, 0)

    # ---- memory
    def lwz(self, rt, offset, ra): self._d(32, rt, ra, offset)
    def lbz(self, rt, offset, ra): self._d(34, rt, ra, offset)
    def lhz(self, rt, offset, ra): self._d(40, rt, ra, offset)
    def lha(self, rt, offset, ra): self._d(42, rt, ra, offset)
    def stw(self, rs, offset, ra): self._d(36, rs, ra, offset)
    def stwu(self, rs, offset, ra): self._d(37, rs, ra, offset)
    def stb(self, rs, offset, ra): self._d(38, rs, ra, offset)
    def lwzx(self, rt, ra, rb): self._x(rt, ra, rb, 23)
    def stwx(self, rs, ra, rb): self._x(rs, ra, rb, 151)
    def eieio(self): self._x(0, 0, 0, 854)

    def _ds(self, op, rt, offset, ra):
        if offset & 3:
            raise ValueError('an 8-byte load or store needs an offset that is a multiple of 4')
        self._d(op, rt, ra, offset)

    def ld(self, rt, offset, ra): self._ds(58, rt, offset, ra)
    def std(self, rs, offset, ra): self._ds(62, rs, offset, ra)

    def get(self, rt, address):
        """rt = the word at a fixed address (rt is used on the way there, so it can't be r0)"""
        self.lis(rt, high(address))
        self.lwz(rt, low(address), rt)

    def put(self, rs, address, scratch=12):
        self.lis(scratch, high(address))
        self.stw(rs, low(address), scratch)

    # ---- comparisons and branches (condition field 0)
    def cmpwi(self, ra, imm): self._d(11, 0, ra, imm)
    def cmpw(self, ra, rb): self._x(0, ra, rb, 0)
    def cmplw(self, ra, rb): self._x(0, ra, rb, 32)

    def _branch(self, label, kind, word):
        self.fixups.append((len(self.words), label, kind))
        self.emit(word)

    def b(self, label): self._branch(label, 'b', 18 << 26)
    def bl(self, label): self._branch(label, 'b', 18 << 26 | 1)
    def blt(self, label): self._branch(label, 'bc', 16 << 26 | 12 << 21 | 0 << 16)
    def bgt(self, label): self._branch(label, 'bc', 16 << 26 | 12 << 21 | 1 << 16)
    def beq(self, label): self._branch(label, 'bc', 16 << 26 | 12 << 21 | 2 << 16)
    def bge(self, label): self._branch(label, 'bc', 16 << 26 | 4 << 21 | 0 << 16)
    def ble(self, label): self._branch(label, 'bc', 16 << 26 | 4 << 21 | 1 << 16)
    def bne(self, label): self._branch(label, 'bc', 16 << 26 | 4 << 21 | 2 << 16)
    def bdnz(self, label): self._branch(label, 'bc', 16 << 26 | 16 << 21)
    def blr(self): self.emit(19 << 26 | 20 << 21 | 16 << 1)
    def bctr(self): self.emit(19 << 26 | 20 << 21 | 528 << 1)
    def mflr(self, rt): self.emit(31 << 26 | rt << 21 | 8 << 16 | 339 << 1)
    def mtlr(self, rs): self.emit(31 << 26 | rs << 21 | 8 << 16 | 467 << 1)
    def mtctr(self, rs): self.emit(31 << 26 | rs << 21 | 9 << 16 | 467 << 1)

    # ---- functions
    @contextlib.contextmanager
    def function(self, name, saves=0, leaf=False):
        """A function of its own; a branch to self.leave returns from it. leaf: calls nothing, saves nothing."""
        self.label(name)
        first = len(self.words)
        self.leave = f'{name}.leave'
        size = self.FRAME + 16 + 8 * (saves + saves % 2)
        if not leaf:
            self.mflr(12)
            self.stw(12, -8, 1)
            for n in range(saves):
                self.std(31 - n, -16 - 8 * n, 1)
            self.stwu(1, -size, 1)
        prologue = len(self.words) - first
        yield
        self.label(self.leave)
        if not leaf:
            self.addi(1, 1, size)
            self.lwz(12, -8, 1)
            self.mtlr(12)
            for n in range(saves):
                self.ld(31 - n, -16 - 8 * n, 1)
        self.blr()
        self.functions.append((name, self.base + 4 * first, len(self.words) - first, prologue))

    def call(self, name, *arguments):
        """A call with up to ten arguments: a number, or ('r', n) for a register (one that is kept over calls,
        so that loading the others can't change it), or ('m', address) for the word at that address."""
        for n, value in enumerate(arguments):
            into = 3 + n if n < 8 else 11
            if isinstance(value, tuple) and value[0] == 'r':
                if value[1] < 14:
                    raise ValueError(f'r{value[1]} may be written while the arguments are loaded')
                self.mr(into, value[1])
            elif isinstance(value, tuple):
                self.get(into, value[1])
            else:
                self.li(into, value)
            if n >= 8:
                self.std(into, 0x50 + 8 * (n - 8), 1)
        self.bl(name)

    def finish(self):
        """The code as bytes, with every branch pointing where its label is."""
        for index, label, kind in self.fixups:
            if label not in self.labels:
                raise ValueError(f'no label {label}')
            if kind == 'address':
                self.words[index] |= self.labels[label] >> 16
                self.words[index + 1] |= self.labels[label] & 0xFFFF
                continue
            distance = self.labels[label] - (self.base + 4 * index)
            if kind == 'bc':
                if not -0x8000 <= distance <= 0x7FFF:
                    raise ValueError(f'{label} is too far away')
                self.words[index] |= distance & 0xFFFC
            else:
                self.words[index] |= distance & 0x03FFFFFC
        self.fixups = []
        return b''.join(w.to_bytes(4, 'big') for w in self.words)
