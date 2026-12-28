# SPDX-License-Identifier: GPL-3.0-or-later
"""MIPS instructions: decode(word, variant) -> Insn, or None for a word the processor has no
instruction for.

Every processor uses the same table, ROWS, plus the rows its own module adds. A row says which
bits must match, which operand form it has and which features the processor needs to have it, so
another processor is a Variant with other features and more rows, never a copy of the table.

When two rows match a word, the one that fixes more bits wins (MIPS32's ROTR is SRL with one more
bit set); two rows that match the same word with neither more exact is a mistake in the table,
which check_table() finds (tools/tests/test_mips_isa.py runs it for every variant).
"""

# ---- operand forms: what a row's instruction reads and writes ---------------------------------
# form -> (general registers read, written, delayed). 'delayed' is the register a load (or a move
# from a coprocessor) writes: on a processor with LOAD_DELAY the next instruction still sees the
# old value.
FORMS = {
    'none': ('', '', ''),
    'd,s,t': ('st', 'd', ''),
    'd,t,sa': ('t', 'd', ''),
    'd,t,s': ('st', 'd', ''),
    't,s,imm': ('s', 't', ''),
    't,s,uimm': ('s', 't', ''),
    't,uimm': ('', 't', ''),
    's,t': ('st', '', ''),       # mult, div: into HI and LO
    'd': ('', 'd', ''),          # mfhi, mflo
    's': ('s', '', ''),          # mthi, mtlo
    'jr': ('s', '', ''),
    'jalr': ('s', 'd', ''),
    'target': ('', '', ''),
    'target,link': ('', '31', ''),
    's,t,rel': ('st', '', ''),
    's,rel': ('s', '', ''),
    's,rel,link': ('s', '31', ''),
    'load': ('s', '', 't'),      # t, imm(s)
    'loadpart': ('s', '', 't'),  # lwl, lwr: also take the bytes they keep from t (Insn.merges)
    'store': ('st', '', ''),
    'copload': ('s', '', ''),    # lwc2: into the coprocessor
    'copstore': ('s', '', ''),
    'mfc': ('', '', 't'),        # mfc0, mfc2, cfc2
    'mtc': ('t', '', ''),
    'cop': ('', '', ''),
}


class Row:
    """One instruction: `name`, the bits that must match (`word & mask == match`), its operand
    `form` (FORMS), the features a processor needs to have it, and facts for the shared parts:
    flow   None, 'branch', 'jump', 'call', 'jump_reg', 'call_reg', 'trap', 'eret' (goes where the
           system coprocessor says, no delay slot), or 'sync' (after it the console must look at
           interrupts again, so the block ends)
    likely the delay slot runs only when the branch is taken
    mem    (bytes, signed, is a store) for a memory access
    cop    the coprocessor it belongs to
    hilo   'r', 'w' or 'rw' for the multiplier's result registers
    traps  it can raise an exception by itself (overflow; memory accesses always can)"""
    __slots__ = ('name', 'mask', 'match', 'form', 'needs', 'flow', 'likely', 'mem', 'cop', 'hilo', 'traps')

    def __init__(self, name, mask, match, form, needs=(), flow=None, likely=False, mem=None, cop=None,
                 hilo='', traps=False):
        assert match & ~mask == 0, name
        self.name, self.mask, self.match, self.form = name, mask, match, form
        self.needs = frozenset(needs)
        self.flow, self.likely, self.mem, self.cop, self.hilo, self.traps = flow, likely, mem, cop, hilo, traps

    def __repr__(self):
        return f'Row({self.name} {self.mask:08x} {self.match:08x})'


def op(name, opcode, form, **kw):
    return Row(name, 0xFC000000, opcode << 26, form, **kw)


def special(name, funct, form, **kw):
    # (unused fields aren't looked at: the processors don't either)
    return Row(name, 0xFC00003F, funct, form, **kw)


def regimm(name, rt, form, **kw):
    return Row(name, 0xFC1F0000, 1 << 26 | rt << 16, form, **kw)


def cop_rs(name, z, rs, form, **kw):
    return Row(name, 0xFFE00000, (16 + z) << 26 | rs << 21, form, cop=z, **kw)


# ---- MIPS I ------------------------------------------------------------------------------------
ROWS = [
    special('sll', 0x00, 'd,t,sa'), special('srl', 0x02, 'd,t,sa'), special('sra', 0x03, 'd,t,sa'),
    special('sllv', 0x04, 'd,t,s'), special('srlv', 0x06, 'd,t,s'), special('srav', 0x07, 'd,t,s'),
    special('jr', 0x08, 'jr', flow='jump_reg'), special('jalr', 0x09, 'jalr', flow='call_reg'),
    special('syscall', 0x0C, 'none', flow='trap'), special('break', 0x0D, 'none', flow='trap'),
    special('mfhi', 0x10, 'd', hilo='r'), special('mthi', 0x11, 's', hilo='w'),
    special('mflo', 0x12, 'd', hilo='r'), special('mtlo', 0x13, 's', hilo='w'),
    special('mult', 0x18, 's,t', hilo='w'), special('multu', 0x19, 's,t', hilo='w'),
    special('div', 0x1A, 's,t', hilo='w'), special('divu', 0x1B, 's,t', hilo='w'),
    special('add', 0x20, 'd,s,t', traps=True), special('addu', 0x21, 'd,s,t'),
    special('sub', 0x22, 'd,s,t', traps=True), special('subu', 0x23, 'd,s,t'),
    special('and', 0x24, 'd,s,t'), special('or', 0x25, 'd,s,t'),
    special('xor', 0x26, 'd,s,t'), special('nor', 0x27, 'd,s,t'),
    special('slt', 0x2A, 'd,s,t'), special('sltu', 0x2B, 'd,s,t'),

    regimm('bltz', 0x00, 's,rel', flow='branch'), regimm('bgez', 0x01, 's,rel', flow='branch'),
    regimm('bltzal', 0x10, 's,rel,link', flow='branch'), regimm('bgezal', 0x11, 's,rel,link', flow='branch'),

    op('j', 0x02, 'target', flow='jump'), op('jal', 0x03, 'target,link', flow='call'),
    op('beq', 0x04, 's,t,rel', flow='branch'), op('bne', 0x05, 's,t,rel', flow='branch'),
    op('blez', 0x06, 's,rel', flow='branch'), op('bgtz', 0x07, 's,rel', flow='branch'),
    op('addi', 0x08, 't,s,imm', traps=True), op('addiu', 0x09, 't,s,imm'),
    op('slti', 0x0A, 't,s,imm'), op('sltiu', 0x0B, 't,s,imm'),
    op('andi', 0x0C, 't,s,uimm'), op('ori', 0x0D, 't,s,uimm'), op('xori', 0x0E, 't,s,uimm'),
    op('lui', 0x0F, 't,uimm'),

    op('lb', 0x20, 'load', mem=(1, True, False)), op('lh', 0x21, 'load', mem=(2, True, False)),
    op('lwl', 0x22, 'loadpart', mem=(4, False, False)), op('lw', 0x23, 'load', mem=(4, False, False)),
    op('lbu', 0x24, 'load', mem=(1, False, False)), op('lhu', 0x25, 'load', mem=(2, False, False)),
    op('lwr', 0x26, 'loadpart', mem=(4, False, False)),
    op('sb', 0x28, 'store', mem=(1, False, True)), op('sh', 0x29, 'store', mem=(2, False, True)),
    op('swl', 0x2A, 'store', mem=(4, False, True)), op('sw', 0x2B, 'store', mem=(4, False, True)),
    op('swr', 0x2E, 'store', mem=(4, False, True)),

    # the system coprocessor of the R3000A (later processors have their own: feature COP0_R3000)
    cop_rs('mfc0', 0, 0x00, 'mfc', needs=['COP0_R3000']),
    cop_rs('mtc0', 0, 0x04, 'mtc', needs=['COP0_R3000'], flow='sync'),
    Row('rfe', 0xFE00003F, 0x42000010, 'none', needs=['COP0_R3000'], cop=0, flow='sync'),
]

# the PlayStation's geometry coprocessor: the moves and the command word (what a command does is
# the console's part, MIPS_COP2_OP)
GTE_ROWS = [
    cop_rs('mfc2', 2, 0x00, 'mfc', needs=['GTE']), cop_rs('cfc2', 2, 0x02, 'mfc', needs=['GTE']),
    cop_rs('mtc2', 2, 0x04, 'mtc', needs=['GTE']), cop_rs('ctc2', 2, 0x06, 'mtc', needs=['GTE']),
    Row('cop2', 0xFE000000, 0x4A000000, 'cop', needs=['GTE'], cop=2),
    op('lwc2', 0x32, 'copload', needs=['GTE'], mem=(4, False, False), cop=2),
    op('swc2', 0x3A, 'copstore', needs=['GTE'], mem=(4, False, True), cop=2),
]


class Variant:
    """One processor: its name, features, table rows, byte order and register width in bits.
    `emit(insn, ctx)` is its meaning plug (semantics.emit for the R3000A), `block_end(ctx)` an
    optional one called before a block's last jump (the PSP's vector prefixes need it),
    `cost(insn)` the cycles an instruction is charged (default 1; what the console's reference charges),
    `skipped_slot_costs` whether a likely branch that isn't taken pays for the slot it skips,
    feature WAITS: the code says where time passes besides `cost`: what overlaps a load, the multiplier, the instruction
    cache's lines (mips_state.h, "waits"),
    feature WHOLE_STORES: SB and SH hand the bus the whole register, as the processor does; hardware registers that don't
    look at the size take all of it (the console's macros cut it for memory),
    `runs_past(branch)` whether emit's check='taken' runs on past this branch when it isn't taken
    (branch None: a block that only ends because another begins),
    `again(ctx)` lines before a block's branch back to its own start (a loop that only waits needn't run every round),
    `condition(insn, ctx)` a branch's condition as C (default semantics.condition), `headers` what
    the generated files include besides mips_ops.h."""

    def __init__(self, name, features, rows, little=True, bits=32, emit=None, block_end=None, condition=None,
                 headers=('r3000a_cop0.h',), cost=None, skipped_slot_costs=False,
                 runs_past=None, again=None):
        self.name, self.features = name, frozenset(features)
        self.little, self.bits, self.emit, self.block_end = little, bits, emit, block_end
        self.cost, self.skipped_slot_costs = cost or (lambda insn: 1), skipped_slot_costs
        self.runs_past, self.again = runs_past or (lambda branch: True), again
        self.condition, self.headers = condition or _condition, tuple(headers)
        self.rows = [r for r in rows if r.needs <= self.features]
        self._by_op = {}
        for r in sorted(self.rows, key=lambda r: -bin(r.mask).count('1')):
            assert r.mask >> 26 == 0x3F, r   # every row fixes the opcode
            self._by_op.setdefault(r.match >> 26, []).append(r)

    def has(self, feature):
        return feature in self.features


class Insn:
    """A decoded instruction. reads / writes / delayed are bit masks of general registers with
    register 0 left out; `merges`: LWL and LWR also use their target register's old bytes, and
    take them from a load just before them without waiting."""
    __slots__ = ('row', 'word', 'pc', 'op', 'rs', 'rt', 'rd', 'sa', 'imm', 'uimm', 'code',
                 'reads', 'writes', 'delayed', 'merges', 'flow', 'likely', 'mem', 'target')

    def __init__(self, row, word, pc):
        self.row, self.word, self.pc, self.op = row, word, pc, row.name
        self.rs, self.rt, self.rd = word >> 21 & 31, word >> 16 & 31, word >> 11 & 31
        self.sa, self.uimm = word >> 6 & 31, word & 0xFFFF
        self.imm = (self.uimm ^ 0x8000) - 0x8000
        self.code = word >> 6 & 0xFFFFF
        field = {'s': 1 << self.rs, 't': 1 << self.rt, 'd': 1 << self.rd}
        r, w, delayed = FORMS[row.form]
        reads = 0
        for c in r:
            reads |= field[c]
        self.reads = reads & ~1
        self.writes = (1 << 31 if w == '31' else field[w] if w else 0) & ~1
        self.delayed = (field[delayed] if delayed else 0) & ~1
        self.merges = row.form == 'loadpart'
        self.flow, self.likely, self.mem = row.flow, row.likely, row.mem
        self.target = None   # where a branch or jump with a fixed target goes
        if self.flow == 'branch':
            self.target = (pc + 4 + self.imm * 4) & 0xFFFFFFFF
        elif self.flow in ('jump', 'call'):
            self.target = (pc + 4) & 0xF0000000 | (word & 0x3FFFFFF) << 2

    @property
    def has_slot(self):
        """Whether a delay slot follows."""
        return self.flow in ('branch', 'jump', 'call', 'jump_reg', 'call_reg')

    def __repr__(self):
        return f'{self.pc:08x}: {self.op} ({self.word:08x})'


def _normalise_r3000(word):
    """The R3000A looks at only part of the rt field of opcode 1: bit 0 picks BLTZ or BGEZ, and it
    links only when the other four bits are 1000."""
    if word >> 26 == 1:
        rt = word >> 16 & 31
        word = word & ~(31 << 16) | ((rt & 1) | (0x10 if rt & 0x1E == 0x10 else 0)) << 16
    return word


def decode(word, variant, pc=0):
    if variant.has('REGIMM_LOOSE'):
        word = _normalise_r3000(word)
    for r in variant._by_op.get(word >> 26, ()):
        if word & r.mask == r.match:
            return Insn(r, word, pc)
    return None


def check_table(variant):
    """Pairs of rows that match a common word with neither more exact than the other (none in a
    correct table)."""
    bad = []
    for rows in variant._by_op.values():
        for i, a in enumerate(rows):
            for b in rows[i + 1:]:
                common = a.mask & b.mask
                if a.match & common == b.match & common:
                    if a.mask == b.mask or common not in (a.mask, b.mask):
                        bad.append((a, b))
    return bad


def _emit32(insn, ctx):
    from . import semantics
    return semantics.emit(insn, ctx)


def _condition(insn, ctx):
    from . import semantics
    return semantics.condition(insn, ctx)


_R3000 = ['MIPS1', 'COP0_R3000', 'LOAD_DELAY', 'REGIMM_LOOSE']
R3000A = Variant('R3000A', _R3000 + ['GTE', 'WAITS', 'WHOLE_STORES'], ROWS + GTE_ROWS, emit=_emit32)      # PlayStation
R3000A_IOP = Variant('R3000A_IOP', _R3000, ROWS, emit=_emit32)                    # PS2's I/O processor
VARIANTS = {v.name: v for v in (R3000A, R3000A_IOP)}
