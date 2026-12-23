# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/arm/isa.py: the ARM and Thumb decoder every ARM console shares.

Examples here are instructions we wrote, with the fields they must come out as. LiveTest goes
further where LLVM's `llvm-mc` is installed (it is skipped elsewhere): every regular instruction the
decoder recognises among random words is written as assembly (tools/arm/text.py) and assembled again,
and the bits must come back; and what LLVM takes for an instruction, the decoder must know too.
"""
import os
import random
import re
import shutil
import subprocess
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from arm import isa  # noqa: E402
from arm.text import text  # noqa: E402

LLVM_MC = shutil.which('llvm-mc') or next((p for v in range(30, 13, -1) if (p := shutil.which(f'llvm-mc-{v}'))), None)


def arm(word, arch=isa.V4T):
    return isa.decode(word, False, arch)


def thumb(half, arch=isa.V4T):
    return isa.decode(half, True, arch)


class Fields(unittest.TestCase):
    def check(self, insn, op, **fields):
        self.assertIsNotNone(insn)
        self.assertEqual(insn.op, op)
        for name, want in fields.items():
            self.assertEqual(getattr(insn, name), want, name)

    def test_data(self):
        self.check(arm(0xE0910182), 'ADD', rd=0, rn=1, rm=2, shift=('lsl', 3), sets_flags=True, cond=14, flow=None)
        self.check(arm(0x03A00CFF), 'MOV', rd=0, imm=0xFF00, carry=0, cond=0, rn=None)
        self.check(arm(0xE3B00102), 'MOV', imm=0x80000000, carry=1)
        self.check(arm(0xE3B00001), 'MOV', imm=1, carry=None)
        self.check(arm(0xE1A00061), 'MOV', shift=('rrx', 1))
        self.check(arm(0xE1A00231), 'MOV', rm=1, rs=2, shift=('lsr', None))
        self.check(arm(0xE1500001), 'CMP', rd=None, rn=0, rm=1, sets_flags=True)
        self.check(arm(0xE1A00021), 'MOV', shift=('lsr', 32))

    def test_multiplies_keep_their_registers_apart(self):
        self.check(arm(0xE0010392), 'MUL', rd=1, rm=2, rs=3, ra=None)
        self.check(arm(0xE0214392), 'MLA', rd=1, rm=2, rs=3, ra=4)
        self.check(arm(0xE0821394), 'UMULL', rd=1, rt2=2, rm=4, rs=3)      # rd: the lower half
        insn = arm(0xE0E21394)
        self.check(insn, 'SMLAL')
        self.assertEqual(insn.reads, 0b11110)
        self.assertEqual(insn.writes, 0b00110)

    def test_loads_and_stores(self):
        insn = arm(0xE5910004)
        self.check(insn, 'LDR', rd=0, rn=1, imm=4)
        self.assertEqual(insn.mem, isa.Mem(4))
        self.assertEqual(arm(0xE4120004).mem, isa.Mem(4, add=False, index=False, writeback=True))
        self.assertEqual(arm(0xE1D100D4).mem, isa.Mem(1, signed=True))
        insn = arm(0xE7821103)
        self.assertEqual((insn.op, insn.rm, insn.shift, insn.reads, insn.writes), ('STR', 3, ('lsl', 2), 0b1110, 0))
        insn = arm(0xE92D4010)
        self.assertEqual((insn.op, insn.reglist, insn.reads, insn.writes), ('STM', 0x4010, 0x6010, 0x2000))
        self.assertFalse(arm(0xE4900001).writes == 0)
        self.assertFalse(arm(0xE4911004).regular)       # the loaded register is the moved base

    def test_where_code_goes(self):
        self.check(arm(0xEAFFFFFE), 'B', flow='jump', target=-8)
        self.check(arm(0xEB000001), 'BL', flow='call', target=4)
        self.assertEqual(arm(0xEB000001).writes, 1 << 14 | 1 << 15)
        for word in (0xE12FFF1E, 0xE1A0F00E, 0xE8BD8010, 0xE49DF004):    # bx lr; mov pc,lr; pop {r4,pc}; pop {pc}
            self.assertEqual(arm(word).flow, 'return', hex(word))
        for word in (0xE12FFF13, 0xE08FF100, 0xE79FF100, 0xE1A0F003):
            self.assertEqual(arm(word).flow, 'computed', hex(word))
        self.assertEqual(thumb(0xBD10).flow, 'return')
        self.assertEqual(thumb(0x4770).flow, 'return')
        self.assertEqual(thumb(0x4687).flow, 'computed')

    def test_thumb_shares_the_meanings(self):
        self.check(thumb(0x1C48), 'ADD', rd=0, rn=1, imm=1, sets_flags=True, size=2)
        self.check(thumb(0x3001), 'ADD', rd=0, rn=0, imm=1)
        self.check(thumb(0x4248), 'RSB', rd=0, rn=1, imm=0)
        self.check(thumb(0x0008), 'MOV', rd=0, rm=1, shift=None, sets_flags=True)
        self.check(thumb(0x4348), 'MUL', rd=0, rm=1, rs=0)
        self.check(thumb(0x4801), 'LDR', rd=0, rn=15, imm=4)
        self.check(thumb(0xA001), 'ADR', rd=0, imm=4)
        self.check(thumb(0xB081), 'SUB', rd=13, rn=13, imm=4, sets_flags=False)
        self.check(thumb(0x4448), 'ADD', rd=0, rn=0, rm=9, sets_flags=False)
        self.assertTrue(thumb(0xC803).mem.writeback is False and thumb(0xC806).mem.writeback)   # ldm r0,{r0,r1}: r0 is loaded

    def test_thumb_call_is_one_instruction(self):
        code = {0: 0xF000, 2: 0xF802, 4: 0xF7FF, 6: 0xEFFE, 8: 0xF000}
        at = lambda a, arch=isa.V4T: isa.decode_at(code.get, None, a, True, arch)
        insn = at(0)
        self.check(insn, 'BL', size=4, flow='call')
        self.assertEqual(isa.target_of(insn, 0x1000, True), (0x1008, True))
        self.assertEqual(at(4).op, 'BL_PREFIX')                       # ARMv4T has no BLX
        self.assertEqual(at(8).op, 'BL_PREFIX')                       # nothing behind it
        self.assertIsNone(at(10))

    def test_versions(self):
        self.assertIsNone(thumb(0x2001, isa.V4))
        self.assertIsNone(arm(0xE12FFF1E, isa.V4))
        self.assertIsNone(arm(0xF57FF01F))
        self.assertIsNone(arm(0xE6BF0F31))                            # rev: ARMv6
        self.assertFalse(arm(0xEE000A81).regular)                     # a coprocessor nobody claimed
        self.assertIsNone(thumb(0xDE00))

    def test_unused_thumb_codes(self):
        """The halfwords ARMv4T gives no meaning, by their first byte (ARM's Thumb table)."""
        holes = {h >> 8 for h in range(0x10000) if thumb(h) is None}
        self.assertEqual(holes, {0x47, 0xB1, 0xB2, 0xB3, *range(0xB6, 0xBC), 0xBE, 0xBF, 0xDE, *range(0xE8, 0xF0)})

    def test_text(self):
        self.assertEqual(text(arm(0x00910182)), 'addseq r0, r1, r2, lsl #3')
        self.assertEqual(text(arm(0xE8BD8FF0)), 'ldmia sp!, {r4-r11, pc}')
        self.assertEqual(text(arm(0xEB000001), 0x100000), 'bl 0x0010000c')


@unittest.skipUnless(LLVM_MC, "llvm-mc isn't installed")
class LiveTest(unittest.TestCase):
    """The decoder against LLVM, on random words."""
    COUNT = int(os.environ.get('RECOMP_ARM_ISA_COUNT', '6000'))

    def run_mc(self, triple, lines, *more):
        return subprocess.run([LLVM_MC, f'-triple={triple}', *more], input='\n'.join(lines) + '\n', text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def assemble(self, triple, texts):
        """Each text's bits, or None where LLVM refuses it."""
        lines = ['.syntax unified'] + texts
        out = [None] * len(texts)
        done = self.run_mc(triple, lines, '-show-encoding', '-filetype=asm')
        bad = {int(m[1]) - 2 for m in re.finditer(r'<stdin>:(\d+):\d+: error', done.stderr)}
        good = [i for i in range(len(texts)) if i not in bad]
        if bad:
            done = self.run_mc(triple, ['.syntax unified'] + [texts[i] for i in good], '-show-encoding', '-filetype=asm')
        codes = re.findall(r'encoding: \[([^\]]*)\]', done.stdout)
        self.assertEqual(len(codes), len(good), done.stderr[:500])
        for i, code in zip(good, codes):
            out[i] = bytes(int(b, 16) for b in code.split(','))
        return out

    def check(self, triple, is_thumb, words, arch):
        known, texts = [], []
        for word in words:
            insn = isa.decode(word, is_thumb, arch)
            if insn is None or not insn.regular or insn.ext or insn.op in ('BL_PREFIX', 'BL_SUFFIX', 'COP'):
                continue
            if not is_thumb and insn.op in ('ADD', 'SUB') and insn.rn == 15 and insn.imm is not None:
                continue            # (LLVM reads these as ADR and puts the constant together its own way)
            known.append(word)
            texts.append(text(insn, 0, is_thumb, exact=True))
        wrong = []
        for word, line, code in zip(known, texts, self.assemble(triple, texts)):
            if code != word.to_bytes(2 if is_thumb else 4, 'little'):
                wrong.append(f'{word:x}: {line} -> {code and code[::-1].hex()}')
        self.assertEqual(wrong[:12], [], f'{len(wrong)} of {len(known)}')
        self.assertGreater(len(known), len(words) // 20)

    def test_every_thumb_halfword_comes_back(self):
        self.check('thumbv4t', True, range(0x10000), isa.V4T)

    def test_arm_words_come_back(self):
        rng = random.Random(20261222)
        words = []
        for _ in range(self.COUNT):
            w = rng.getrandbits(32)
            if rng.random() < 0.85:
                w = w & 0x0FFFFFFF | rng.choice((0xE, 0xE, 0xE, 0x1, 0xB)) << 28
            words.append(w)
        self.check('armv4t', False, words, isa.V4T)

    def test_no_arm_instruction_is_missing(self):
        """What LLVM disassembles for ARMv4T without a doubt must be an instruction here too."""
        rng = random.Random(4)
        words = [rng.getrandbits(28) | 0xE << 28 for _ in range(self.COUNT)]
        done = self.run_mc('armv4t', [' '.join(f'0x{b:02x}' for b in w.to_bytes(4, 'little')) for w in words], '-disassemble')
        doubted = {int(m[1]) - 1 for m in re.finditer(r'<stdin>:(\d+):\d+: warning', done.stderr)}
        # (for this version it also shows some of ARMv5's, ARMv6's media and exclusive store
        # instructions, and an MSR that names no part of the register)
        later = lambda w: (w & 0x0E000010 == 0x06000010 or w & 0x0F9000F0 == 0x01800090 or w & 0x0FBFF000 == 0x0320F000 or
                           arm(w, isa.V5TE) is not None)
        missing = [f'{w:x}' for i, w in enumerate(words) if i not in doubted and arm(w) is None and not later(w)]
        self.assertEqual(missing[:20], [], f'{len(missing)}')


class CompilersOwnForms(unittest.TestCase):
    def test_compare_of_two_low_registers_in_the_long_form(self):
        """clang -O0 writes cmp r0, r1 as 4508 between LDREX and STREX. Refused, it took the whole function along"""
        for arch in (isa.V6K, isa.V7A):
            insn = isa.decode_at(lambda a: 0x4508, lambda a: 0x45084508, 0x1000, True, arch)
            self.assertEqual((insn.op, insn.rn, insn.rm, insn.regular), ('CMP', 0, 1, True))
        self.assertFalse(isa.decode_at(lambda a: 0x4508, lambda a: 0x45084508, 0x1000, True, isa.V4T).regular)     # (not on older ones)


class WrittenRegisters(unittest.TestCase):
    def test_the_list_is_what_the_code_writes(self):
        """Insn.writes against the C++ of the same instruction: flow.py works with the one, the program runs the other"""
        from arm import flow, semantics
        numbers = random.Random(20261222)
        words = [0xE1910F9F, 0xE1B12F9F, 0xE1D10F9F, 0xE0010392]    # ldrex, ldrexd, ldrexb, mul: too rare among random numbers
        for n in range(60000):
            w = numbers.getrandbits(32)
            if n % 2:
                w = w & 0x0FFFFFFF | 0xE0000000
            if n % 3 == 0:                      # (where ARMv5TE's multiplies, LDRD, STREX and their like are)
                w = w & 0xF9FFFFFF | 0x01000000
            if n % 30 == 0:
                w = w & 0xFE8000FF | 0x01800F90
            words.append(w)
        image = flow.Image([flow.Segment(0, b''.join(w.to_bytes(4, 'little') for w in words), code=True)])
        finder = flow.Finder(image, isa.V6K)
        kinds = set()
        for n, w in enumerate(words):
            insn = finder.at(4 * n, False)
            if insn is None or not insn.regular or insn.flow:
                continue
            text = '\n'.join(semantics.emit(insn, 4 * n, semantics.Context(isa.V6K, False)))
            written = sum(1 << r for r in {int(r) for r in re.findall(r'ARM_R\((\d+)\) = (?!=)', text)})
            self.assertEqual(insn.writes & 0x7FFF, written, f'{w:08x} {insn.op}: {text}')
            kinds.add(insn.op)
        self.assertGreaterEqual(kinds, {'SMLA', 'SMLAL16', 'SMULW', 'QADD', 'LDRD', 'STRD', 'STREX', 'LDREX', 'SWP', 'STM', 'LDM', 'MUL'})


if __name__ == '__main__':
    unittest.main()
