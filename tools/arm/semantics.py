# SPDX-License-Identifier: GPL-3.0-or-later
"""What ARM and Thumb instructions do: from a decoded instruction (isa.py) to C statements.

  emit(insn, pc, ctx) -> list of C lines      what happens when the instruction's condition holds
  condition(cond) -> C expression             whether it does; None for "always"
  test(insn) -> C expression                  the same for a whole instruction (Thumb-2's CBZ asks a register)

The C uses only macros that each console defines for itself, so nothing here knows a memory map, a
timing or a system call (runtime/arm/arm_state.h has the register ones):

  ARM_R(n)  ARM_N ARM_Z ARM_C ARM_V           registers and flags, readable and writable
  ARM_CPSR()  ARM_SET_CPSR(value, mask)       the flags as one word
  ARM_LD8/LD16/LD32(address, seq)             the aligned item that holds the address
  ARM_ST8/ST16/ST32(address, value, seq)      seq: 1 when it follows the access before it
  ARM_LD16U/LD32U, ARM_ST16U/ST32U            any address (versions with the UNALIGNED feature only)
  ARM_SWI(number, pc)  ARM_UNDEF(word, pc)
  ARM_GOTO(address, thumb)                    go on there; nothing after it runs

and the inline functions of runtime/arm/arm_ops.h. The statements keep their own names (a b n t v to co co2 cf
vf) in blocks of their own; a macro must not use one of those for a variable outside it. An instruction with `ext` set goes to its own
file's emit(insn, pc); ARMv7-A's also gets ctx.

Where versions of the processor differ, one method of Vary below decides. OPEN names the cases
nobody has checked against a reference yet: don't rely on them (nds's table in ARM.md).
"""
from arm import isa
from arm.isa import COMPARES, LOGICAL, LR, PC

OPEN = {
    # ARMv4T is checked (below); what is left concerns ARMv5TE, to check against melonDS
    'pc-with-register-shift': 'PC as an operand beside a shift by a register: + 12 on v4T, assumed for v5TE too',
    'odd-halfword': 'LDRH and LDRSH at an odd address on v5TE: the aligned halfword assumed',
    'stored-pc': 'the PC value STR and STM store: + 12 on v4T, assumed for v5TE too (v6K: + 8)',
    'stm-base': 'STM with writeback and its base in the list, not first: the moved address on v4T, assumed for v5TE too',
    'empty-list': 'LDM and STM with an empty list: a console hands them to its interpreter (no compiler writes them)',
}
# How ARMv4T does it, checked against mGBA 0b40863f (tools/gba_test runs both, instruction by
# instruction) and, where the two differ, by reading NanoBoyAdvance 55b5cf0 and running jsmolka's test programs (a7113b6):
#   PC beside a register shift, and the PC value stored: + 12, both emulators.
#   Halfwords at odd addresses: LDRH turns the aligned halfword by 8 bits, LDRSH gives the signed byte there. Both.
#   C after MULS and MLAS: ARM calls it meaningless. Here it stays. The real chip leaves a bit of its multiplier's
#     inner state (NanoBoyAdvance works it out); mGBA's ARM forms leave the carry of whatever shift came last, by
#     accident, its Thumb form leaves C alone.
#   STM with its base in the list, not first: the chip and NanoBoyAdvance store the moved address, as here. mGBA
#     stores the old one, so an Advance game on mGBA goes through mGBA's own function (emit_blocks.py).
#   Empty list: PC alone is moved and the base goes on by 64 bytes; mGBA goes up even for the forms that count down.


class Vary:
    """What differs between processor versions."""

    def __init__(self, arch):
        self.arch = arch
        self.unaligned = 'UNALIGNED' in arch            # else a word load rotates the aligned word
        self.pc_load_switches = 'V5' in arch            # LDR, LDM, POP into pc choose ARM or Thumb by bit 0
        self.stored_pc = 8 if 'V6' in arch else 12
        self.shifted_pc = 8 if 'V6' in arch else 12     # (v6K: unpredictable, no compiler writes it)
        # LDM with writeback and the base in the list (nds, from melonDS 068ef39, A_LDM in src/ARMInterpreter_LoadStore.cpp; CREDITS.md): v4T keeps the
        # loaded value; v5TE keeps the moved address if the base is the only register or not the last
        self.ldm_base_moves = 'V5' in arch and 'V6' not in arch
        self.odd_half_turns = 'V5' not in arch          # LDRH at an odd address turns the halfword, LDRSH reads a byte


class Context:
    """What emit() needs to know about where the code is. A module that can be loaded anywhere
    overrides address(); a console whose code can't change may answer literal()."""

    turned_loads = False    # True: the console's ARM_LD16 and ARM_LD32 already give what the processor makes of
                            # an address that isn't a multiple of the size, because its memory code does it

    def __init__(self, arch, thumb=False):
        self.arch, self.thumb, self.vary = arch, thumb, Vary(arch)

    def address(self, value):
        """An address inside the program, as C"""
        return f'0x{value & 0xFFFFFFFF:08x}u'

    def goto(self, value, thumb):
        """Leaves for an address (C text) in a state ('0', '1' or C text), as one C statement"""
        return f'ARM_GOTO({value}, {thumb});'

    def goto_value(self, value, switches):
        """Leaves for an address the program computed, given as it stands. switches: its bit 0 chooses the state"""
        if switches:
            return f'{{ const uint32_t t = {value}; {self.goto("t & (t & 1u ? ~1u : ~3u)", "t & 1u")} }}'
        return self.goto(f'({value}) & {"~1u" if self.thumb else "~3u"}', str(int(self.thumb)))

    def literal(self, address):
        """The word at a fixed address if it can never change (C text), else None"""
        return None


def condition(cond):
    return ('ARM_Z', '!ARM_Z', 'ARM_C', '!ARM_C', 'ARM_N', '!ARM_N', 'ARM_V', '!ARM_V', 'ARM_C && !ARM_Z', '!ARM_C || ARM_Z',
            'ARM_N == ARM_V', 'ARM_N != ARM_V', '!ARM_Z && ARM_N == ARM_V', 'ARM_Z || ARM_N != ARM_V', None)[cond]


def test(insn):
    if insn.op in ('CBZ', 'CBNZ'):
        return f'ARM_R({insn.rn}) {"==" if insn.op == "CBZ" else "!="} 0u'
    return condition(insn.cond)


class _Emitter:
    def __init__(self, insn, pc, ctx):
        self.i, self.pc, self.ctx = insn, pc, ctx

    def r(self, n, ahead=None):
        if n != PC:
            return f'ARM_R({n})'
        return self.ctx.address(self.pc + (ahead or (4 if self.ctx.thumb else 8)))

    def goto(self, value, switches):
        return self.ctx.goto_value(value, switches)

    # ---- data processing ----
    def operand(self, want_carry):
        """The second operand -> (statements before, value, carry or None)"""
        i = self.i
        if i.rm is None:
            return '', f'0x{i.imm:x}u', None if i.carry is None else str(i.carry)
        kind, amount = i.shift or ('lsl', 0)
        if i.rs is not None and i.shift:
            ahead = None if self.ctx.thumb else self.ctx.vary.shifted_pc
            # (co: the carry out, which is the old C when the amount is 0. Only read when it is wanted: else the C++ would
            # read ARM_C for every `lsl r1, r2, r3`, and C would count as read there by whoever follows the flags)
            before = f'uint32_t co = {"ARM_C" if want_carry else "0u"}; const uint32_t b = arm_{kind}({self.r(i.rm, ahead)}, ARM_R({i.rs}) & 0xFFu, &co); '
            return before, 'b', 'co' if want_carry else None
        v = self.r(i.rm)
        if kind == 'lsl':
            return '', f'{v} << {amount}' if amount else v, f'({v} >> {32 - amount} & 1u)' if amount else None
        if kind == 'rrx':
            return '', f'((uint32_t)ARM_C << 31 | {v} >> 1)', f'({v} & 1u)'
        carry = f'({v} >> {amount - 1} & 1u)'
        if kind == 'lsr':
            return '', '0u' if amount == 32 else f'{v} >> {amount}', carry
        if kind == 'asr':
            return '', f'(uint32_t)((int32_t){v} >> {min(amount, 31)})', carry
        return '', f'arm_turn({v}, {amount})', carry

    def data(self):
        i, op = self.i, self.i.op
        ahead = self.ctx.vary.shifted_pc if i.rs is not None and i.shift and not self.ctx.thumb else None
        a = self.r(i.rn, ahead) if i.rn is not None else None
        before, b, carry = self.operand(i.sets_flags)
        if i.sets_flags and i.rd == PC:
            return [f'ARM_UNDEF(0x{i.word:08x}u, {self.ctx.address(self.pc)});']   # (leaves an exception: no user program does)
        if not i.sets_flags:
            value = {'AND': f'{a} & ({b})', 'EOR': f'{a} ^ ({b})', 'SUB': f'{a} - ({b})', 'RSB': f'({b}) - {a}', 'ADD': f'{a} + ({b})',
                     'ADC': f'{a} + ({b}) + ARM_C', 'SBC': f'{a} - ({b}) - !ARM_C', 'RSC': f'({b}) - {a} - !ARM_C', 'ORR': f'{a} | ({b})',
                     'MOV': b, 'BIC': f'{a} & ~({b})', 'MVN': f'~({b})', 'ORN': f'{a} | ~({b})'}[op]
            if i.rd == PC:
                return [f'{{ {before}{self.goto(value, False)} }}']
            return [f'{{ {before}ARM_R({i.rd}) = {value}; }}' if before else f'ARM_R({i.rd}) = {value};']
        keep = '' if op in COMPARES else f' ARM_R({i.rd}) = v;'
        if op in LOGICAL:
            value = {'AND': f'{a} & ({b})', 'TST': f'{a} & ({b})', 'EOR': f'{a} ^ ({b})', 'TEQ': f'{a} ^ ({b})', 'ORR': f'{a} | ({b})',
                     'MOV': b, 'BIC': f'{a} & ~({b})', 'MVN': f'~({b})', 'ORN': f'{a} | ~({b})'}[op]
            # the value first: the carry's register may be the one that is written
            carried = f' const uint32_t co2 = {carry}; ARM_C = (uint8_t)co2;' if carry is not None else ''
            return [f'{{ {before}const uint32_t v = {value};{carried} ARM_N = (uint8_t)(v >> 31); ARM_Z = v == 0;{keep} }}']
        first, second, take, carry_in = {'ADD': (a, b, 0, '0u'), 'CMN': (a, b, 0, '0u'), 'ADC': (a, b, 0, 'ARM_C'),
                                         'SUB': (a, b, 1, '1u'), 'CMP': (a, b, 1, '1u'), 'SBC': (a, b, 1, 'ARM_C'),
                                         'RSB': (b, a, 1, '1u'), 'RSC': (b, a, 1, 'ARM_C')}[op]
        # a - b is a + ~b + 1, and with a borrow a + ~b + C: one adder does it all, as in the processor
        return [f'{{ {before}uint32_t cf, vf; const uint32_t v = arm_add_flags({first}, {"~" if take else ""}({second}), {carry_in}, &cf, &vf); '
                f'ARM_N = (uint8_t)(v >> 31); ARM_Z = v == 0; ARM_C = (uint8_t)cf; ARM_V = (uint8_t)vf;{keep} }}']

    def multiply(self):
        i = self.i
        m, s = self.r(i.rm), self.r(i.rs)
        if i.op in ('MUL', 'MLA'):
            value = f'{m} * {s}' + (f' + {self.r(i.ra)}' if i.ra is not None else '')
            if not i.sets_flags:
                return [f'ARM_R({i.rd}) = {value};']
            return [f'{{ const uint32_t v = {value}; ARM_R({i.rd}) = v; ARM_N = (uint8_t)(v >> 31); ARM_Z = v == 0; }}']
        product = f'(uint64_t){m} * {s}' if i.op[0] == 'U' else f'(uint64_t)((int64_t)(int32_t){m} * (int32_t){s})'
        if i.op.endswith('LAL'):
            product += f' + ((uint64_t)ARM_R({i.rt2}) << 32 | ARM_R({i.rd}))'
        flags = ' ARM_N = (uint8_t)(v >> 63); ARM_Z = v == 0;' if i.sets_flags else ''
        return [f'{{ const uint64_t v = {product}; ARM_R({i.rd}) = (uint32_t)v; ARM_R({i.rt2}) = (uint32_t)(v >> 32);{flags} }}']

    # ---- memory ----
    def moved(self):
        """The base register's value and the base with the offset added -> (base, moved)"""
        i, m = self.i, self.i.mem
        if i.rn == PC:
            base = self.pc + (4 if self.ctx.thumb else 8) & (~3 if self.ctx.thumb else ~0)
            if i.rm is None:
                return self.ctx.address(base), self.ctx.address(base + (i.imm if m.add else -i.imm))
            base = self.ctx.address(base)
        else:
            base = f'ARM_R({i.rn})'
        sign = '+' if m.add else '-'
        if i.rm is None:
            return base, f'{base} {sign} {i.imm}u' if i.imm else base
        return base, f'{base} {sign} ({self.operand(False)[1]})'

    def loaded(self, a):
        m, v = self.i.mem, self.ctx.vary
        if m.size == 1:
            return f'(uint32_t)(int32_t)(int8_t)ARM_LD8({a}, 0)' if m.signed else f'ARM_LD8({a}, 0)'
        if m.size == 2:
            half = f'ARM_LD16U({a}, 0)' if v.unaligned else f'ARM_LD16({a}, 0)'
            if v.odd_half_turns:
                if m.signed:
                    turned = half if self.ctx.turned_loads else f'arm_turn({half}, ({a} & 1u) * 8u)'
                    return f'arm_signed_half({turned}, {a} & 1u)'
                return half if self.ctx.turned_loads else f'arm_turn({half}, ({a} & 1u) * 8u)'
            return f'(uint32_t)(int32_t)(int16_t){half}' if m.signed else half
        if self.ctx.turned_loads:
            return f'ARM_LD32({a}, 0)'
        return f'ARM_LD32U({a}, 0)' if v.unaligned else f'arm_turn(ARM_LD32({a}, 0), ({a} & 3u) * 8u)'

    def load(self):
        i, m = self.i, self.i.mem
        base, moved = self.moved()
        if i.rn == PC and i.rm is None and m.size == 4 and i.rd != PC and not m.writeback:
            known = self.ctx.literal(self.pc + (4 if self.ctx.thumb else 8) + (i.imm if m.add else -i.imm) & (~3 if self.ctx.thumb else ~0))
            if known is not None:
                return [f'ARM_R({i.rd}) = {known};']
        simple = not m.writeback and i.rd != PC and ('+' not in moved and '-' not in moved or self.ctx.vary.unaligned or
                                                               self.ctx.turned_loads or m.size == 1 or m.size == 2 and not self.ctx.vary.odd_half_turns)
        if simple:
            return [f'ARM_R({i.rd}) = {self.loaded(moved)};']
        out = f'{{ const uint32_t a = {moved if m.index else base}; '
        if m.writeback and not m.index:
            out += f'const uint32_t n = {moved}; '
        out += f'const uint32_t v = {self.loaded("a")}; '
        if m.writeback:
            out += f'ARM_R({i.rn}) = {"a" if m.index else "n"}; '
        out += self.goto('v', self.ctx.vary.pc_load_switches) if i.rd == PC else f'ARM_R({i.rd}) = v;'
        return [out + ' }']

    def store(self):
        i, m = self.i, self.i.mem
        base, moved = self.moved()
        value = self.r(i.rd, self.ctx.vary.stored_pc)
        kind = {1: 'ARM_ST8', 2: 'ARM_ST16', 4: 'ARM_ST32'}[m.size] + ('U' if self.ctx.vary.unaligned and m.size > 1 else '')
        cast = {1: '(uint8_t)', 2: '(uint16_t)', 4: ''}[m.size]
        if not m.writeback:
            return [f'{kind}({moved}, {cast}{value}, 0);']
        out = f'{{ const uint32_t n = {moved}, v = {value}; {kind}({"n" if m.index else base}, {cast}v, 0); '
        return [out + f'ARM_R({i.rn}) = n; }}']

    def swap(self):
        i, size = self.i, self.i.mem.size
        load = f'ARM_LD8(a, 0)' if size == 1 else f'arm_turn(ARM_LD32(a, 0), (a & 3u) * 8u)'
        return [f'{{ const uint32_t a = ARM_R({i.rn}), v = {load}; ARM_ST{size * 8}(a, {"(uint8_t)" if size == 1 else ""}{self.r(i.rm)}, 0); '
                f'ARM_R({i.rd}) = v; }}']

    def block(self):
        i, m, vary = self.i, self.i.mem, self.ctx.vary
        if not i.reglist or m.user or i.rn == PC:
            return [f'ARM_UNDEF(0x{i.word:0{i.size * 2}x}u, {self.ctx.address(self.pc)});']
        listed = [n for n in range(16) if i.reglist >> n & 1]
        total = 4 * len(listed)
        first = (4 if m.index else 0) if m.add else (-total if m.index else 4 - total)
        end = f'ARM_R({i.rn}) {"+" if m.add else "-"} {total}u'
        out = [f'{{ const uint32_t a = ARM_R({i.rn}){f" + {first}u" if first > 0 else f" - {-first}u" if first else ""};']
        at = lambda k: f'a + {4 * k}u' if k else 'a'
        if m.store:
            # (the base itself: its old value if it is stored first, else the moved one)
            if m.writeback:
                out.append(f'  const uint32_t n = {end};')
            for k, n in enumerate(listed):
                value = 'n' if n == i.rn and m.writeback and k else self.r(n, vary.stored_pc)
                out.append(f'  ARM_ST32({at(k)}, {value}, {int(k > 0)});')
            if m.writeback:
                out.append(f'  ARM_R({i.rn}) = n;')
            return out + ['}']
        held = i.reglist >> i.rn & 1
        stays = held and vary.ldm_base_moves and (len(listed) == 1 or listed[-1] != i.rn)
        if m.writeback and stays:
            out.append(f'  const uint32_t n = {end};')
        elif m.writeback:
            out.append(f'  ARM_R({i.rn}) = {end};')
        for k, n in enumerate(listed):
            if n == PC:
                out.append(f'  const uint32_t to = ARM_LD32({at(k)}, {int(k > 0)});')
            else:
                out.append(f'  ARM_R({n}) = ARM_LD32({at(k)}, {int(k > 0)});')
        if m.writeback and stays:
            out.append(f'  ARM_R({i.rn}) = n;')
        if listed[-1] == PC:
            out.append('  ' + self.goto('to', vary.pc_load_switches))
        return out + ['}']

    # ---- everything else ----
    def branch(self):
        i, thumb = self.i, self.ctx.thumb
        after = f'{self.ctx.address(self.pc + i.size)}{" | 1u" if thumb else ""}'
        if i.op == 'BX':
            return [self.goto(self.r(i.rm), True)]
        if i.op == 'BL_PREFIX':
            return [f'ARM_R({LR}) = {self.ctx.address(self.pc + 4 + i.imm)};']
        if i.op == 'BL_SUFFIX':
            return [f'{{ const uint32_t t = ARM_R({LR}) + {i.imm}u; ARM_R({LR}) = {after}; {self.ctx.goto("t & ~1u", "1")} }}']
        to, state = isa.target_of(i, self.pc, thumb)
        jump = self.ctx.goto(self.ctx.address(to), str(int(state)))
        return [jump] if i.op == 'B' else [f'ARM_R({LR}) = {after};', jump]

    def status(self):
        i = self.i
        if i.op == 'MRS':
            return [f'ARM_R({i.rd}) = ARM_CPSR();' if not i.imm else f'ARM_UNDEF(0x{i.word:08x}u, {self.ctx.address(self.pc)});']
        if i.lsb:
            return [f'ARM_UNDEF(0x{i.word:08x}u, {self.ctx.address(self.pc)});']
        mask = sum(0xFF << (8 * k) for k in range(4) if i.reglist >> k & 1)
        return [f'ARM_SET_CPSR({self.r(i.rm) if i.rm is not None else f"0x{i.imm:x}u"}, 0x{mask:08x}u);']


def emit(insn, pc, ctx):
    """The C statements (a list of lines) for an instruction at address pc."""
    if insn.ext == 'v7a':
        return isa.extension('v7a').emit(insn, pc, ctx)
    if insn.ext:
        return isa.extension(insn.ext).emit(insn, pc)
    e = _Emitter(insn, pc, ctx)
    op = insn.op
    if op in isa.DATA_OPS:
        return e.data()
    if op == 'ADR':
        return [f'ARM_R({insn.rd}) = {ctx.address((pc + 4 & ~3) + insn.imm)};']
    if op in ('MUL', 'MLA', 'UMULL', 'UMLAL', 'SMULL', 'SMLAL'):
        return e.multiply()
    if op in ('SWP', 'SWPB'):
        return e.swap()
    if op in ('LDM', 'STM'):
        return e.block()
    if op == 'LDR':
        return e.load()
    if op == 'STR':
        return e.store()
    if op in ('B', 'BL', 'BLX', 'BX', 'BL_PREFIX', 'BL_SUFFIX'):
        return e.branch()
    if op == 'SVC':
        return [f'ARM_SWI(0x{insn.imm:x}u, {ctx.address(pc)});']
    if op in ('MRS', 'MSR'):
        return e.status()
    return [f'ARM_UNDEF(0x{insn.word:0{insn.size * 2}x}u, {ctx.address(pc)});']
