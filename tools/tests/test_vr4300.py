#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The VR4300's instruction table against LLVM's reading of 4925 words, and its model against 1206
instructions run by the emulator ares.

  python test_vr4300.py [--help] [unittest's options]
  N64_TESTS = the folder with llvm-words.txt and ares-instructions.txt (default: n64-tests beside this file; without it
  what needs it is skipped)
  N64_RUN=1 also runs the three test cartridges to their end
"""
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
from mips import isa, vr4300, vr4300_model as model      # noqa: E402
from words import TESTS as DATA, needs                  # noqa: E402

# LLVM's short names for some words of an instruction
SHORT = {'neg': 'sub', 'negu': 'subu', 'not': 'nor', 'beqz': 'beq', 'bnez': 'bne', 'beqzl': 'beql',
         'bnezl': 'bnel', 'b': 'beq', 'nop': 'sll', 'move': 'or'}
# words LLVM reads and the VR4300's manual has no instruction for: PREF is MIPS IV; the VR4300 has no
# coprocessor 2 loads and stores
NOT_VR4300 = {'pref', 'lwc2', 'ldc2', 'swc2', 'sdc2'}


def lines(name):
    with open(os.path.join(DATA, name), encoding='utf-8') as f:
        return [line.rstrip('\n') for line in f if line.strip() and line[0] != '#']


class Words(unittest.TestCase):
    def test_no_word_means_two_things(self):
        self.assertEqual(isa.check_table(vr4300.VR4300), [])

    @needs(DATA)
    def test_llvm_reads_the_same(self):
        checked = 0
        for line in lines('llvm-words.txt'):
            word, name = line.split()[:2]
            i = isa.decode(int(word, 16), vr4300.VR4300)
            mine = i.op if i and vr4300.written_by_compiler(i) else '-'
            if name in NOT_VR4300 or '$fcc' in line and '$fcc0' not in line:   # (condition bits 1-7: MIPS IV)
                name = '-'
            elif i and i.op == 'cop0.none':     # (no assembler has a name for them)
                mine = '-'
            elif name == 'sync':        # LLVM prints it with bits set that no assembler sets
                mine = i.op
            self.assertEqual(mine, SHORT.get(name, name), line)
            checked += 1
        self.assertEqual(checked, 4925)

    def test_flow(self):
        def flow(word):
            i = isa.decode(word, vr4300.VR4300)
            return i.flow, i.likely, i.has_slot
        self.assertEqual(flow(0x42000018), ('eret', False, False))
        self.assertEqual(flow(0x5020FFFF), ('branch', True, True))
        self.assertEqual(flow(0xBC100000), ('sync', False, False))      # instruction cache
        self.assertEqual(flow(0xBC110000), (None, False, False))        # data cache
        self.assertEqual(flow(0x40806000), ('sync', False, False))      # mtc0
        self.assertEqual(flow(0x45030001), ('branch', True, True))

    def test_other_processors_unchanged(self):
        self.assertIsNone(isa.decode(0x42000018, isa.R3000A))
        self.assertIsNone(isa.decode(0x5020FFFF, isa.R3000A))
        self.assertEqual(isa.decode(0x40806000, isa.R3000A).row.needs, {'COP0_R3000'})


def pairs(text, base=10):
    return {int(k): int(v, 16) for k, v in (p.split('=') for p in text.split())}


class SetUp(model.Model):
    """As the file describes it: there is no TLB, any address outside the memory is an address error."""

    def address(self, addr, store):
        if (addr & 0xFFFFFFFF) >> 30 != 2:
            raise model.Raised(model.ADES if store else model.ADEL, bad=addr)
        return super().address(addr, store)


def run(line):
    """What differs after the instruction, in the file's own form."""
    head, gpr, fpr, memory, _ = (p.strip() for p in line.split('|'))
    word, status, fcr31, hi, lo = (int(v, 16) for v in head.split())
    ram = bytearray(0x10000)
    ram[0x1000:0x1004] = word.to_bytes(4, 'big')
    ram[0x4000:0x4010] = b''.join(int(w, 16).to_bytes(4, 'big') for w in memory.split())
    m = SetUp(model.Memory(0x80000000, ram), status)
    m.pc, m.fcr31, m.hi, m.lo = model.wide(0x80001000), fcr31, hi, lo
    for regs, given in ((m.r, gpr), (m.f, fpr)):
        for n, v in pairs(given).items():
            regs[n] = v
    before = m.r[:], m.f[:], bytes(m.memory.data)
    m.step()
    if m.branch is not None:
        m.step()
    out = {'pc': m.pc}
    if m.raised:
        code, cop, slot = m.raised
        out['exc'] = 0x100000 + code + 0x100 * cop + 0x10000 * slot
    out.update({f'r{n}': v for n, v in enumerate(m.r) if v != before[0][n]})
    out.update({f'f{n}': v for n, v in enumerate(m.f) if v != before[1][n]})
    for name, new, old in (('hi', m.hi, hi), ('lo', m.lo, lo), ('fcr31', m.fcr31, fcr31), ('ll', m.ll, 0),
                           ('epc', m.cop0[14], 0), ('badva', m.cop0[8], 0)):
        if new != old:
            out[name] = new
    if m.memory.data != before[2]:
        h = 0xCBF29CE484222325
        for n in range(0, len(m.memory.data), 4):
            h = (h ^ int.from_bytes(m.memory.data[n:n + 4], 'big')) * 0x100000001B3 & model.M64
        out['mem'] = h
    return out


def machine(words, status=0x34000000, at=0x1000):
    """A model with these words at 80001000 (and an ERET at both exception vectors)."""
    ram = bytearray(0x10000)
    for where, ws in ((at, words), (0x000, [0x42000018]), (0x180, [0x42000018])):
        ram[where:where + 4 * len(ws)] = b''.join(w.to_bytes(4, 'big') for w in ws)
    return model.Model(model.Memory(0x80000000, ram), status)


class System(unittest.TestCase):
    """What the ares file doesn't cover, from the manual: chapters 5 and 6, sections 16.5 and 16.6."""

    def test_exception_in_a_delay_slot_and_back(self):
        m = machine([0x10000003, 0x0000000C])                       # b; syscall
        m.step(); m.step()
        self.assertEqual(m.raised, (model.SYS, 0, True))
        self.assertEqual((m.pc, m.cop0[14]), (model.wide(0x80000180), model.wide(0x80001000)))
        self.assertEqual((m.cop0[13] >> 31, m.cop0[13] >> 2 & 31, m.cop0[12] & 2), (1, 8, 2))
        m.ll = 1
        m.step()                                                     # eret
        self.assertEqual((m.pc, m.cop0[12] & 2, m.ll), (model.wide(0x80001000), 0, 0))

    def test_eret_after_an_error(self):
        m = machine([0x42000018], 0x34000006)                        # ERL and EXL
        m.cop0[30], m.cop0[14] = model.wide(0x80002000), model.wide(0x80003000)
        m.step()
        self.assertEqual((m.pc, m.cop0[12] & 7), (model.wide(0x80002000), 2))

    def test_second_exception_keeps_the_first_address(self):
        m = machine([0x0000000D], 0x34000002)                        # break while EXL is set
        m.cop0[14] = 0x1234
        m.step()
        self.assertEqual((m.pc, m.cop0[14], m.cop0[13] >> 2 & 31), (model.wide(0x80000180), 0x1234, 9))

    def test_bootstrap_vectors(self):
        m = machine([0x0000000D], 0x34400000)
        m.step()
        self.assertEqual(m.pc, model.wide(0xBFC00380))

    def test_tlb(self):
        # tlbwi; lw v0, 4(a0); sw v0, 4(a0); lw v0, 0x1004(a0)
        m = machine([0x42000002, 0x8C820004, 0xAC820004, 0x8C821004])
        m.r[4] = 0x00400000
        m.cop0[0], m.cop0[5], m.cop0[10] = 3, 0, 0x00400005           # index, 4 KiB pages, address and ASID 5
        m.cop0[2], m.cop0[3] = 0x3 << 6 | 2, 0x5 << 6                 # page 3, valid, not writable; page 5, not valid
        m.memory.data[0x3004:0x3008] = b'\x81\x02\x03\x04'
        m.step(); m.step()
        self.assertEqual((m.raised, m.r[2]), (None, model.wide(0x81020304)))
        m.step()
        self.assertEqual((m.raised[0], m.cop0[8], m.pc), (model.MOD, 0x00400004, model.wide(0x80000180)))
        m.cop0[12] &= ~2
        m.pc = model.wide(0x8000100C)
        m.step()                                                     # known, but not valid: the general vector
        self.assertEqual((m.raised[0], m.cop0[8], m.pc), (model.TLBL, 0x00401004, model.wide(0x80000180)))
        m.cop0[12] &= ~2
        m.cop0[10] = 6                                                # another ASID: no entry, the refill vector
        m.pc = model.wide(0x80001004)
        m.step()
        self.assertEqual((m.raised[0], m.pc), (model.TLBL, model.wide(0x80000000)))
        self.assertEqual(m.cop0[10], 0x00400006)
        self.assertEqual(m.cop0[4] & 0x7FFFFF, 0x00400004 >> 13 << 4)

    def test_64_bit_kernel_addresses(self):
        # lw v0, 0(a0) with KX: xkphys is the physical address itself, mapped segments miss to the vector of their own
        for at, status, code, pc in ((0x9000000000003000, 0x34000080, None, 0x80001004), (0x9000000000003000, 0x34000000, model.ADEL, 0x80000180),
                                     (0x9000000100003000, 0x34000080, model.ADEL, 0x80000180), (0xC000000000003000, 0x34000080, model.TLBL, 0x80000080),
                                     (0x0000000000003000, 0x340000A0, model.TLBL, 0x80000080), (0x0000000000003000, 0x34000080, model.TLBL, 0x80000000),
                                     (0x0000000000003000, 0x34000000, model.TLBL, 0x80000000),
                                     (0x9000000080003000, 0x34000080, model.ADEL, 0x80000180)):
            m = machine([0x8C820000], status)
            m.memory.data[0x3000:0x3004] = b'\x01\x02\x03\x04'
            m.r[4], m.cop0[20] = at, 0xFFFFFFFFFFFFFFFF
            m.step()
            self.assertEqual((m.raised and m.raised[0], m.pc), (code, model.wide(pc)), hex(at))
            if code is None:
                self.assertEqual(m.r[2], 0x01020304)
            else:
                self.assertEqual(m.cop0[8], at)
            if code == model.TLBL and status & 0x80:                    # figure 6-10
                self.assertEqual(m.cop0[20], 0xFFFFFFFE00000010 | (0x180000000 if at >> 62 else 0), hex(at))
            else:
                self.assertEqual(m.cop0[20], 0xFFFFFFFFFFFFFFFF)

    def test_code_at_a_mapped_address(self):
        m = machine([0x24020007], at=0x3000)                          # li v0, 7
        m.tlb[0] = [0, 0x00400000, 3 << 6 | 3, 3]
        m.pc = 0x00400000
        m.step()
        self.assertEqual((m.raised, m.r[2], m.pc), (None, 7, 0x00400004))

    def test_code_outside_the_memory(self):
        m = machine([])
        m.pc = model.wide(0x87F214E8)
        m.step()
        self.assertEqual((m.raised[0], m.cop0[8], m.cop0[14]), (model.ADEL, model.wide(0x87F214E8), model.wide(0x87F214E8)))

    def test_code_at_a_mapped_address_outside_the_memory(self):
        m = machine([])
        m.tlb[0] = [0, 0x007FE000, 0x3FE << 6 | 7, 0x3FF << 6 | 7]
        m.pc = 0x007FE004
        m.step()
        self.assertEqual((m.raised[0], m.cop0[8], m.cop0[14]), (model.ADEL, 0x007FE004, 0x007FE004))

    def test_the_timer_and_who_is_told(self):
        # mfc0 v0, Count; mtc0 v1, Compare; mfc0 v0, Status; mtc0 v1, Random; mtc0 v1, Count; tlbwr; dmfc0 v0, Random
        m, told = machine([0x40024800, 0x40835800, 0x40026000, 0x40830800, 0x40834800, 0x42000006, 0x40220800]), []
        m.cop0_read = lambda n: (told.append(('read', n)), m.cop0.__setitem__(n, 20 + n))
        m.cop0_write = lambda n: told.append(('written', n, m.cop0[n]))
        m.r[3], m.cop0[13] = 5, 0x8700
        m.step()
        self.assertEqual((m.r[2], m.cop0[13]), (29, 0x8700))
        m.step()
        self.assertEqual((m.cop0[13], m.cop0[11]), (0x700, 5))         # only the timer's interrupt is taken back
        for _ in range(5):
            m.step()
        self.assertEqual((m.raised, m.r[2]), (None, 21))
        self.assertEqual(told, [('read', 9), ('written', 11, 5), ('written', 9, 5), ('read', 1), ('read', 1)])

    def test_probe_and_read(self):
        m = machine([0x42000008, 0x42000001, 0x42000008])            # tlbp; tlbr; tlbp
        m.tlb[7] = [0x1E000, 0x00440000, 0x47, 0x87]
        m.cop0[10] = 0x00450000 & ~0x1FFF
        m.step()
        self.assertEqual(m.cop0[0], 7)                                # (inside the 64 KiB pages' pair)
        m.step()
        self.assertEqual([m.cop0[n] for n in (5, 10, 2, 3)], [0x1E000, 0x00440000, 0x47, 0x87])
        m.cop0[10] = 0x00800000
        m.step()
        self.assertEqual(m.cop0[0], 1 << 31)

    def test_moves(self):
        m = machine([0x40824000, 0x40A27000, 0x40837000, 0x40237000, 0x40826800, 0x40823000])
        m.r[2], m.r[3] = 0x123456789ABCDEF0, 0x80000000
        m.step()
        self.assertEqual(m.cop0[8], 0)                                # BadVAddr can't be written
        m.step()
        self.assertEqual(m.cop0[14], 0x123456789ABCDEF0)              # dmtc0
        m.step()
        self.assertEqual(m.cop0[14], 0xFFFFFFFF80000000)              # mtc0 extends the sign
        m.step()
        self.assertEqual(m.r[3], 0xFFFFFFFF80000000)
        m.r[2] = 0xFFFFFFFF
        m.step()
        self.assertEqual(m.cop0[13], 0x300)                           # Cause: only the software interrupts
        m.r[2], m.cop0[1] = 5, 9
        m.step()
        self.assertEqual((m.cop0[6], m.cop0[1]), (5, 31))             # Wired puts Random back

    def test_user_mode_may_not(self):
        # eret; daddu; ld; lwu; dmfc1; lw v0, 0(a0); sw v0, 0(a1); lw v0, 0(a2)
        words = [0x42000018, 0x0000102D, 0xDCC20000, 0x9CC20000, 0x44220000, 0x8C820000, 0xACA20000, 0x8CC20000]
        RI, no_cop0 = (model.RI, 0, False), (model.CPU, 0, False)
        bad, wrong = (model.ADEL, 0, False), (model.ADES, 0, False)
        for status, want in ((0x24000010, [no_cop0, RI, RI, RI, RI, bad, wrong, None]),        # user
                             (0x24000030, [no_cop0, None, None, None, None, bad, wrong, None]),    # and UX
                             (0x24000008, [no_cop0, RI, RI, RI, RI, bad, None, None]),         # supervisor
                             (0x24000048, [no_cop0, None, None, None, None, bad, None, None]),     # and SX
                             (0x24000012, [None] * 8)):                                        # in a handler: kernel
            for n, expected in enumerate(want):
                m = machine(words)
                m.cop0[12] = status
                m.tlb[0] = [0, 0x00400000, 1 << 6 | 7, 5]
                m.tlb[1] = [0, model.wide(0xC0000000), 2 << 6 | 7, 5]
                m.r[4], m.r[5], m.r[6] = model.wide(0x80002000), model.wide(0xC0000000), 0x00400000
                m.pc = 0x00400000 + 4 * n
                m.step()
                self.assertEqual(m.raised, expected, f'{status:x} {n}')
        m = machine(words)
        m.cop0[12], m.pc = 0x24000010, model.wide(0x80001004)       # its code can't lie there either
        m.step()
        self.assertEqual((m.raised, m.cop0[8]), (bad, model.wide(0x80001004)))

    def test_64_bit_numbers_outside_kernel_mode(self):
        # chapters 16 and 17: DMFC0, DMTC0 (to BadVAddr) and what makes a 64-bit whole number; CVT.S.L, CVT.D.L and
        # CVT.W.S are allowed
        wide_ones = [0x40226000, 0x40A24000, 0x46000025, 0x46200025, 0x46000008, 0x46200009, 0x4600000A, 0x4620000B]
        allowed = [0x40026000, 0x46A00020, 0x46A00021, 0x46000024]
        RI = (model.RI, 0, False)
        for status, narrow in ((0x34000010, True), (0x34000030, False), (0x34000008, True), (0x34000048, False), (0x34000012, False), (0x34000000, False),
                               (0x34000050, True), (0x34000028, True)):       # (the last two: the other mode's bit)
            for word in wide_ones + allowed:
                m = machine([word], status)
                m.tlb[0], m.pc = [0, 0x00400000, 1 << 6 | 7, 5], 0x00400000
                m.step()
                self.assertEqual(m.raised, RI if narrow and word in wide_ones else None, f'{status:x} {word:08x}')
        for word, cop in ((0x40226000, 0), (0x46000025, 1)):         # a coprocessor that isn't allowed comes first
            m = machine([word], 0x04000010)
            m.tlb[0], m.pc = [0, 0x00400000, 1 << 6 | 7, 5], 0x00400000
            m.step()
            self.assertEqual(m.raised, (model.CPU, cop, False))

    def test_codes_of_coprocessor_0_without_an_operation(self):
        # 16.7: with bit 25 set, all codes but the five and 010000 do nothing, whatever lies between
        five = {1: 'tlbr', 2: 'tlbwi', 6: 'tlbwr', 8: 'tlbp', 0x18: 'eret'}
        for code in range(64):
            for between in (0, 0x00800040, 0x01FFFFC0, 0x00155540):
                word = 0x42000000 | between | code
                i = isa.decode(word, vr4300.VR4300)
                self.assertEqual(i and i.op, five.get(code, None if code == 0x10 else 'cop0.none'), hex(word))
                if code in five:
                    continue
                for status, allowed in ((0x34000000, True), (0x34000010, True), (0x24000000, True), (0x24000010, False), (0x24000008, False)):
                    if code == 0x10 and not allowed:
                        continue
                    m = machine([word])
                    m.cop0[12], m.tlb[0], m.pc = status, [0, 0x00400000, 1 << 6 | 7, 5], 0x00400000
                    m.r[1:] = range(100, 131)
                    before = m.r[:], m.cop0[:], [e[:] for e in m.tlb], bytes(m.memory.data), m.hi, m.lo
                    m.step()
                    if allowed and code != 0x10:
                        self.assertEqual((m.raised, m.pc), (None, 0x00400004), hex(word))
                        self.assertEqual((m.r, m.cop0, m.tlb, bytes(m.memory.data), m.hi, m.lo), before, hex(word))
                    else:
                        self.assertEqual(m.raised, (model.RI if allowed else model.CPU, 0, False), hex(word))
        for word in (0x40600000, 0x41000000, 0x41E00000):           # other codes in bits 25..21: reserved, as before
            self.assertIsNone(isa.decode(word, vr4300.VR4300))

    def test_coprocessor_2(self):
        for word in (0x48820000, 0x4A000000):
            for status, want in ((0x34000000, (model.CPU, 2, False)), (0x74000000, (model.RI, 0, False))):
                m = machine([word], status)
                m.step()
                self.assertEqual((m.raised, m.cop0[13] >> 28 & 3), (want, want[1]))

    def test_interrupts(self):
        for status, cause, branch, want in ((0x34000401, 0x400, None, True), (0x34000401, 0x800, None, False), (0x34000400, 0x400, None, False),
                                            (0x34000403, 0x400, None, False), (0x34000405, 0x400, None, False), (0x34000401, 0x400, 8, False)):
            m = machine([0])
            m.cop0[12], m.cop0[13], m.branch = status, cause, branch
            self.assertEqual((m.interrupt(), m.raised), (want, (model.INT, 0, False) if want else None))
            self.assertEqual(m.pc, model.wide(0x80000180 if want else 0x80001000))

    def test_register_0_stays_0(self):
        m = machine([0x24000005, 0x00001021])                         # addiu zero, zero, 5; move v0, zero
        m.step(); m.step()
        self.assertEqual((m.r[0], m.r[2]), (0, 0))


class Programs(unittest.TestCase):
    @unittest.skipUnless(os.environ.get('N64_RUN'), 'N64_RUN=1 runs the three cartridges, some minutes')
    @needs(DATA)
    def test_cartridges_compute_what_the_pc_computed(self):
        import json
        same = '00000000 00000bc3 00000000 00000bb8 00000000 8ed16544 8e7fd2a0 f6e849da '
        for name, last in (('mips2-O2', 'e999a904'), ('mips2-Os', 'e999a904'), ('mips3-O2', 'a06a7689')):
            with self.subTest(name):
                with open(os.path.join(DATA, name + '.z64'), 'rb') as f:
                    m = model.boot(f.read())
                with open(os.path.join(DATA, name + '.expected.json'), encoding='utf-8') as f:
                    result = int(json.load(f)['result_at'], 16)
                while not m.memory.done and m.steps < 20_000_000:
                    m.step()
                    self.assertIsNone(m.raised)
                self.assertEqual(' '.join(f'{m.memory.read(result + 4 * n, 4):08x}' for n in range(9)), same + last)


class Meaning(unittest.TestCase):
    @needs(DATA)
    def test_ares_does_the_same(self):
        wrong = []
        given = lines('ares-instructions.txt')
        for line in given:
            want = {k: int(v, 16) for k, v in (p.split('=') for p in line.split('|')[-1].split())}
            got = run(line)
            if got != want:
                word = int(line.split()[0], 16)
                insn = isa.decode(word, vr4300.VR4300)
                wrong.append(f'{insn and insn.op}: {line}\n    got ' + ' '.join(f'{k}={v:x}' for k, v in got.items()))
        self.assertEqual(len(given), 1206)
        self.assertEqual(wrong, [], f'{len(wrong)} of {len(given)}\n' + '\n'.join(wrong[:40]))


if __name__ == '__main__':
    if '--help' in sys.argv or '-h' in sys.argv:
        print(__doc__)
    unittest.main()
