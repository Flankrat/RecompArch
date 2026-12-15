# SPDX-License-Identifier: GPL-2.0-or-later
"""PowerPC 750CL (Gekko/Broadway) instruction decoder, built on the isa.yaml tables in ppc_isa.py.

  from ppc import decode
  ins = decode(0x7C632214)          # add r3,r3,r4
  ins.op, ins.rd, ins.ra, ins.rb    # -> 'add', 3, 3, 4

decode(word) returns an Insn: .w (the word), .op (isa.yaml's base mnemonic, or 'illegal'),
.rc and .oe (the Rc and OE bits as flags, never folded into .op, except for the record-only
mnemonics such as 'addic.', 'andi.' and 'stwcx.', which always have .rc set) and the operand
fields as attributes (rd, ra, rb, simm, li, spr, ps_d, ...; FIELD_ATTRS below). Those names
and decode()'s signature are what tools/recomp.py, analyze.py, coverage.py and the tests use.
disasm(addr, word) gives a one-line text form for debugging; from the command line:
  python tools/ppc.py [--addr ADDR] WORD...     (words in hex; --help)

The opcode and field definitions come from powerpc-rs isa.yaml (ppc_isa.py, MIT, regenerated
with tools/gen_ppc_isa.py). This file only decides how a word is looked up in them:

* Decoding goes by the primary opcode and the extended opcode, as the PowerPC opcode maps do;
  reserved bits (isa.yaml's bitmask also covers them) are not checked, so an invalid form
  decodes as its instruction and the recompiler sees it. Words no instruction has are 'illegal'.
* The extended opcode's width follows the instruction form (PowerPC Programming Environments
  Manual for 32-bit microprocessors, appendix A; IBM 750CL User's Manual, paired-single tables):
  X/XL/XFX/XFL forms 10 bits (bits 21-30); XO form 9 bits (22-30, bit 21 is OE); A form
  5 bits (26-30, bits 21-25 are frC or reserved); the paired-single indexed loads and stores
  (psq_lx, ...) 6 bits (25-30, W and I sit in 21-24). Where forms share a primary opcode the
  wider extended opcode is looked up first, as the opcode maps lay them out.
"""
from ppc_isa import FIELDS, MODIFIERS, OPCODES

# Primary opcodes that have an extended opcode (the rest are identified by the primary alone)
EXTENDED_PRIMARIES = (4, 19, 31, 59, 63)

# tlbia: optional in the PowerPC architecture and not implemented by the 750CL, so isa.yaml
# doesn't have it, but the decoder has always named it so that a game word using it is
# reported by name. Same shape as ppc_isa.OPCODES; encoding from the PowerPC Programming
# Environments Manual for 32-bit microprocessors (X form, primary 31, extended opcode 370).
# (fsqrt/fsqrts, also not on the 750CL, come from isa.yaml's Ppc64 extension in ppc_isa.py.)
ARCH_OPCODES = (
    ('tlbia', 0x7C0002E4, 0xFFFFFFFF, (), ()),
)

# The decoder's attribute names (the interface other tools read) and the isa.yaml field each
# one reads. Several names share a field where the forms give the same bits different roles.
FIELD_ATTRS = {
    'rd': 'rD', 'rs': 'rS', 'frd': 'frD', 'frs': 'frS', 'crbd': 'crbD', 'bo': 'BO', 'to': 'TO',
    'crfd': 'crfD',
    'ra': 'rA', 'fra': 'frA', 'crba': 'crbA', 'bi': 'BI',
    'crfs': 'crfS', 'sr': 'sr',
    'rb': 'rB', 'frb': 'frB', 'crbb': 'crbB', 'sh': 'SH', 'nb': 'NB',
    'rc_': 'frC', 'frc': 'frC', 'mb': 'MB',
    'me': 'ME',
    'simm': 'simm', 'uimm': 'uimm', 'bd': 'BD', 'li': 'LI',
    'spr': 'spr', 'tbr': 'tbr', 'crm': 'crm', 'fm': 'mtfsf_FM',
    'ps_d': 'ps_offset', 'ps_w': 'ps_W', 'ps_i': 'ps_I', 'psx_w': 'ps_WX', 'psx_i': 'ps_IX',
}
# Single-bit attributes read from isa.yaml's modifier bits
MODIFIER_ATTRS = {'aa': 'AA', 'lk': 'LK'}

# How .rc is set: never, from bit 31 of the word, or always (record-only mnemonics)
RC_NEVER, RC_BIT, RC_ALWAYS = 0, 1, 2


def field_getter(name):
    """A getter of isa.yaml field `name` from Insn.w: the pieces joined (most significant
    first), sign-extended over their total width if the field is signed, then shifted left.
    It is compiled as one expression with the field's constants in it, because the recompiler
    reads fields millions of times and a loop or bound defaults would slow it down."""
    pieces, signed, shift_left, _kind = FIELDS[name]
    expr, total = '0', 0
    for shift, width in pieces:
        part = f'((s.w >> {shift}) & {(1 << width) - 1})'
        expr = part if total == 0 else f'(({expr} << {width}) | {part})'
        total += width
    if signed:
        sign = 1 << (total - 1)
        expr = f'(({expr} ^ {sign}) - {sign})'
    if shift_left:
        expr = f'({expr} << {shift_left})'
    return eval(f'lambda s: {expr}')


class Insn:
    """One decoded word: w, op, rc, oe, plus a read-only attribute per operand field."""
    __slots__ = ('w', 'op', 'rc', 'oe')

    def __init__(self, word, mnemonic, rc, oe):
        self.w, self.op, self.rc, self.oe = word, mnemonic, rc, oe


# The operand attributes, made from the isa.yaml field and modifier definitions
for _attr, _field in FIELD_ATTRS.items():
    setattr(Insn, _attr, property(field_getter(_field)))
for _attr, _mod in MODIFIER_ATTRS.items():
    setattr(Insn, _attr, property(eval(f'lambda s: (s.w >> {MODIFIERS[_mod]}) & 1')))


def _form(name, pattern, mask, modifiers, args, oe_columns):
    """(extended-opcode width, rc mode) of one opcode entry; width 0 = primary opcode only."""
    primary = pattern >> 26
    record_only = name.endswith('.')
    if primary not in EXTENDED_PRIMARIES:
        # D, I, B, M, SC forms: only the rotates (M form) carry an Rc bit
        return 0, RC_ALWAYS if record_only else RC_BIT if 'Rc' in modifiers else RC_NEVER
    xo10 = (pattern >> 1) & 0x3FF
    if primary == 19:
        return 10, RC_NEVER                      # XL form: bit 31 is LK or reserved
    if (mask >> 1) & 0x3FF == 0x3F:
        return 6, RC_NEVER                       # psq_lx/psq_stx/...: opcode in bits 25-30 only
    rc = RC_ALWAYS if record_only else RC_BIT
    if primary == 31 and (xo10 & 0x1F) in oe_columns:
        return 9, rc                             # XO form (incl. mulhw/mulhwu, OE reserved)
    fp_only = bool(args) and all(FIELDS[a][3] == 'FPR' for a in args)
    if 'frC' in args or (fp_only and (xo10 & 0x1F) >= 18):
        return 5, rc                             # A form: frC named, or reserved for this op
    return 10, rc                                # X, XFX, XFL forms


def _build_tables():
    """Lookup tables: PRIMARY_ENTRIES[p] -> entry, and EXTENDED_TABLES[p] -> [(width mask, {xo: entry})],
    widest first. An entry is (mnemonic, rc mode, has OE)."""
    opcodes = OPCODES + ARCH_OPCODES
    # XO-form columns of the primary-31 map: the 5-bit columns isa.yaml's OE instructions sit in
    oe_columns = {(p >> 1) & 0x1F for _, p, _, mods, _ in opcodes if p >> 26 == 31 and 'OE' in mods}
    primary = [None] * 64
    by_width = {p: {} for p in EXTENDED_PRIMARIES}
    for name, pattern, mask, modifiers, args in opcodes:
        width, rc = _form(name, pattern, mask, modifiers, args, oe_columns)
        p = pattern >> 26
        if width == 0:
            assert primary[p] is None, name
            primary[p] = (name, rc, False)
            continue
        xo = (pattern >> 1) & ((1 << width) - 1)
        table = by_width[p].setdefault(width, {})
        assert xo not in table, (name, table.get(xo))
        table[xo] = (name, rc, width == 9)
    extended = [None] * 64
    for p, widths in by_width.items():
        extended[p] = [((1 << w) - 1, widths[w]) for w in sorted(widths, reverse=True)]
    return primary, extended


PRIMARY_ENTRIES, EXTENDED_TABLES = _build_tables()

# .rc of a word no instruction has: the FP and paired-single maps report the Rc bit
_ILLEGAL_RC_BIT = frozenset((4, 59, 63))


def decode(word):
    """Decodes one 32-bit instruction word into an Insn."""
    primary = word >> 26
    entry = PRIMARY_ENTRIES[primary]
    if entry is None:
        tables = EXTENDED_TABLES[primary]
        if tables is not None:
            x = word >> 1
            for mask, table in tables:           # widest extended opcode first
                entry = table.get(x & mask)
                if entry is not None:
                    break
        if entry is None:
            return Insn(word, 'illegal', primary in _ILLEGAL_RC_BIT and bool(word & 1), False)
    name, rc_mode, has_oe = entry
    rc = bool(word & 1) if rc_mode == RC_BIT else rc_mode == RC_ALWAYS
    return Insn(word, name, rc, has_oe and bool(word & 0x400))


# Argument lists per mnemonic (for disasm), from the same tables
_ARGS = {name: (modifiers, args) for name, _, _, modifiers, args in OPCODES + ARCH_OPCODES}
_PREFIX = {'GPR': 'r', 'FPR': 'f', 'CRField': 'cr', 'GQR': 'qr', 'SR': 'sr'}


def disasm(addr, word):
    """A one-line text form of the word at addr (debugging aid): the base mnemonic with its
    o/./l/a suffixes and its isa.yaml arguments; branch targets as absolute addresses."""
    ins = decode(word)
    if ins.op == 'illegal':
        return f'.long 0x{word:08x}'
    modifiers, args = _ARGS[ins.op]
    text = ins.op
    if ins.oe:
        text += 'o'
    if ins.rc and not text.endswith('.'):
        text += '.'
    for m in ('LK', 'AA'):
        if m in modifiers and (word >> MODIFIERS[m]) & 1:
            text += 'l' if m == 'LK' else 'a'
    shown = []
    for a in args:
        v = _value(ins, a)
        kind = FIELDS[a][3]
        if kind == 'BranchDest':
            v = (v if 'AA' in modifiers and ins.aa else addr + v) & 0xFFFFFFFF
            shown.append(f'0x{v:08x}')
        else:
            shown.append(f'{_PREFIX.get(kind, "")}{v}')
    # D-form memory operands read better as offset(rA)
    for i in range(len(args) - 1):
        if FIELDS[args[i]][3] == 'Offset' and FIELDS[args[i + 1]][3] == 'GPR':
            shown[i:i + 2] = [f'{shown[i]}({shown[i + 1]})']
            break
    return f'{text} {",".join(shown)}' if shown else text


def _value(ins, field):
    """The value of isa.yaml field `field` in ins (getters are cached per field name)."""
    get = _GETTERS.get(field)
    if get is None:
        get = _GETTERS[field] = field_getter(field)
    return get(ins)


_GETTERS = {}


def main():
    import argparse
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--addr', default='80000000', help='address of the first word, hex (for branch targets)')
    ap.add_argument('words', nargs='+', help='instruction words, hex')
    a = ap.parse_args()
    addr = int(a.addr, 16)
    for i, word in enumerate(a.words):
        w = int(word, 16)
        print(f'{addr + 4 * i:08x}  {w:08x}  {disasm(addr + 4 * i, w)}')


if __name__ == '__main__':
    main()
