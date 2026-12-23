# SPDX-License-Identifier: GPL-3.0-or-later
"""The PSP processor's code writer (tools/mips/allegrex.py, vfpu.py) and its arithmetic (runtime/psp).

The written C is compiled and run on made-up registers (psp_vfpu_cases.py). Two questions:
  - does it still do what PPSSPP's interpreter does? (checksums recorded from it, data/psp_golden.json)
  - does the way of calculating that games get (the PSP's own rules for NaNs and tiny numbers, the
    same on every PC) give the same as that for ordinary numbers, and the PSP's values for the others?
"""
import itertools
import json
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)
sys.path.insert(0, TOOLS)
sys.path.insert(0, HERE)

import psp_vfpu_cases as made_up  # noqa: E402
from cxx_compiler import find_cxx  # noqa: E402
from mips import allegrex, isa, vfpu  # noqa: E402

RUNTIME = os.path.join(os.path.dirname(TOOLS), 'runtime')
CXX = find_cxx()


def run_cxx(source):
    """Compiles a program with the PSP arithmetic and returns what it prints, line by line."""
    with tempfile.TemporaryDirectory() as folder:
        cpp, exe = os.path.join(folder, 'test.cpp'), os.path.join(folder, 'test.exe')
        with open(cpp, 'w', encoding='utf-8') as f:
            f.write(source)
        built = subprocess.run(CXX + ['-std=c++20', '-O1', '-I' + RUNTIME, cpp, os.path.join(RUNTIME, 'psp', 'vfpu_math.cpp'), '-o', exe],
                               capture_output=True, text=True)
        if built.returncode:
            raise AssertionError(built.stderr[-4000:])
        return subprocess.run([exe], capture_output=True, text=True, check=True).stdout.split('\n')[:-1]


class Decoding(unittest.TestCase):
    def test_no_word_means_two_things(self):
        for a, b in itertools.combinations(allegrex.ROWS, 2):
            both = a.mask & b.mask
            self.assertNotEqual(a.match & both, b.match & both, f'{a.name} and {b.name}')
        self.assertEqual(isa.check_table(allegrex.ALLEGREX), [])

    def test_known_words(self):
        for word, name in ((0x7C831820, 'wsbh'), (0x00221002, 'rotr'), (0x00021042, None), (0x7C021520, 'bitrev'),
                           (0x7C021420, 'seb'), (0x7C021620, 'seh'), (0x0043102C, 'max'), (0x46020000, 'add.s'), (0x46200000, None), (0x49000000, 'bvf'),
                           (0xD8A40000, 'lv_q'), (0x60010080 | 0x8000, 'vadd'), (0xF3860080 | 0x8000, 'vmzero'), (0xFFFF0000, 'vflush'),
                           (0x24020001, None), (0xD0190000, None)):
            self.assertEqual(allegrex.lookup(word), name, f'{word:08X}')

    def test_registers(self):
        # column C000 and row R000 of matrix 0, and a triple that starts one down
        self.assertEqual(vfpu.vector_regs(0x00, 4), [0, 1, 2, 3])
        self.assertEqual(vfpu.vector_regs(0x20, 4), [0, 4, 8, 12])
        self.assertEqual(vfpu.vector_regs(0x40, 3), [1, 2, 3])
        self.assertEqual(vfpu.vector_regs(0x65, 1), [16 + 4 + 3])
        # a matrix lying down is the same one with rows and columns exchanged
        up, down = vfpu.matrix_regs(0x04, 4), vfpu.matrix_regs(0x24, 4)
        self.assertEqual([list(x) for x in zip(*up)], down)

    def test_what_is_left_to_the_interpreter(self):
        self.assertEqual(sorted(allegrex.interpreted_only()), ['halt', 'mfic', 'mtic'])

    def test_vector_branches(self):
        for word, want in ((0x49000000, ('!((MIPS_VCTRL(3) >> 0) & 1)', False)), (0x49150000, ('((MIPS_VCTRL(3) >> 5) & 1)', False)),
                           (0x490E0000, ('!((MIPS_VCTRL(3) >> 3) & 1)', True)), (0x49130000, ('((MIPS_VCTRL(3) >> 4) & 1)', True))):
            self.assertEqual(vfpu.branch_condition(word), want, f'{word:08X}')


class PendingPrefix(unittest.TestCase):
    VADD = 0x60000000 | 1 << 15 | 1 << 7 | 4 << 16 | 8 << 8 | 12

    def test_a_prefix_costs_nothing_and_is_used_once(self):
        p = vfpu.Prefixes()
        self.assertEqual(vfpu.emit(0xDC0100E4 | 0xF0000, p), [])                 # S: all lanes negated
        first = ' '.join(vfpu.emit(self.VADD, p))
        self.assertIn('^ 0x80000000u', first)
        self.assertTrue(p.is_default())
        self.assertNotIn('^ 0x80000000u', ' '.join(vfpu.emit(self.VADD, p)))

    def test_a_prefix_waiting_at_the_end_goes_to_memory(self):
        p = vfpu.Prefixes()
        vfpu.emit(0xDE000100, p)
        text, interpreter = p.finish()
        self.assertEqual((text, interpreter), (['MIPS_VCTRL(2) = 0x00000100u;'], True))
        self.assertEqual(p.finish(), ([], False))

    def test_a_prefix_from_a_register_is_left_to_the_interpreter(self):
        p = vfpu.Prefixes()
        vfpu.emit(0x48E20080, p)        # mtvc r2, the S prefix
        self.assertEqual(vfpu.emit(self.VADD, p), [f'MIPS_INTERP(s, {vfpu.hexu(self.VADD)});'])
        self.assertTrue(p.is_default())

    def test_only_the_bits_that_exist(self):
        p = vfpu.Prefixes()
        vfpu.emit(0xDEFFFFFF, p)                                                 # D: 12 bits, S and T: 20
        self.assertEqual(p.known[2], 0xFFF)
        self.assertIn('& 0x00000FFFu)', vfpu.emit(0x48E00000 | 2 << 16 | 0x82, vfpu.Prefixes())[-1])     # mtvc r2, the D prefix

    def test_16_byte_accesses_are_announced(self):
        for word in (0xD8A40000, 0xF8A40000):       # lv.q, sv.q
            self.assertTrue(any('MIPS_ALIGN16(' in line for line in vfpu.emit(word, vfpu.Prefixes())))

    def test_loads_leave_it_waiting(self):
        p = vfpu.Prefixes()
        vfpu.emit(0xDC000000, p)
        vfpu.emit(0xD8A40000, p)        # lv.q
        self.assertFalse(p.is_default())


@unittest.skipUnless(CXX, 'no C++ compiler')
class Results(unittest.TestCase):
    def test_same_as_ppsspp(self):
        with open(os.path.join(HERE, 'data', 'psp_golden.json'), encoding='utf-8') as f:
            want = {name: text.split() for name, text in json.load(f)['instructions'].items()}
        cases = made_up.cases()
        lines = run_cxx(made_up.program(cases))
        self.assertEqual(len(lines), len(cases))
        seen, wrong, left_out = {}, [], 0
        for (name, words), line in zip(cases, lines):
            i = seen[name] = seen.get(name, -1) + 1
            got = line.split()[1]
            if got == '-':          # needs the interpreter (a prefix loaded from a register)
                left_out += 1
            elif got[:8] != want[name][i]:
                wrong.append(f'{name} {" ".join(f"{w:08X}" for w in words)}')
        self.assertEqual(wrong, [])
        self.assertEqual(sum(len(v) for v in want.values()), len(cases))
        self.assertLess(left_out, len(cases) // 50)

    def test_both_ways_of_calculating_agree_on_ordinary_numbers(self):
        cases = [c for c in made_up.cases(6, seed=7) if c[0] not in ('mtv', 'vmtvc')]
        # (constants from a prefix can make a denormal or a division by zero out of ordinary numbers)
        cases = [c for c in cases if len(c[1]) == 1 and c[0] not in ('vsbn', 'vwbn')]
        a = run_cxx(made_up.program(cases, True, True))
        b = run_cxx(made_up.program(cases, False, True))
        self.assertEqual([x for x, y in zip(a, b) if x != y], [])
        self.assertGreater(len(a), 350)

    def test_the_psps_own_rules(self):
        """What a PSP gives where PCs differ among themselves (measured by PPSSPP's authors)."""
        one, minus_one, inf, minus_inf = 0x3F800000, 0xBF800000, 0x7F800000, 0xFF800000
        quiet, small, tiny = 0x7FC01234, 0x00800000, 0x00000001
        checks = [
            ('vf_add', inf, minus_inf, 0x7F800001), ('vf_sub', inf, inf, 0x7F800001), ('vf_add', quiet | 0x80000000, one, 0x7F800001),
            ('vf_mul', inf, 0x80000000, 0xFF800001), ('vf_mul', quiet, one, 0x7F800001), ('vf_mul', quiet, minus_one, 0xFF800001),
            ('vf_div', 0, 0, 0x7F800001), ('vf_div', minus_one, 0, minus_inf),
            ('vf_add', tiny, tiny, 0), ('vf_add', 0x80000001, 0x80000000, 0x80000000),        # tiny numbers count as zero...
            ('vf_sub', small + 1, small, 0), ('vf_mul', small, 0x3F000000, 0), ('vf_mul', 0x80800000, 0x3F000000, 0x80000000),   # ...also as a result
            ('vf_mul', 0x3F7FFFFF, small, 0),                    # rounds up to a normal number on a PC, not on a PSP
            ('vf_div', tiny, tiny, 0x7F800001),
            ('vf_min', 0x80000000, 0, 0), ('vf_min', 0, 0x80000000, 0x80000000), ('vf_max', tiny, 0x80000001, 0x80000001),   # a tie: the second
            ('vf_max', inf, quiet, quiet), ('vf_min', minus_inf, 0xFFC00000, 0xFFC00000)]
        calls = '\n'.join(f'    printf("%08X\\n", {f}({vfpu.hexu(a)}, {vfpu.hexu(b)}));' for f, a, b, _ in checks)
        singles = [('vfpu_sin', one, one), ('vfpu_sin', 0x40000000, 0x80000000), ('vfpu_cos', 0, one), ('vfpu_cos', one, 0x80000000),
                   ('vfpu_rcp', 0x40000000, 0x3F000000), ('vfpu_sqrt', 0x40800000, 0x40000000), ('vfpu_log2', 0x41000000, 0x40400000),
                   ('vfpu_exp2', 0x40400000, 0x41000000), ('vfpu_sqrt', minus_one, 0x7F800001), ('vfpu_rcp', 0x80000000, minus_inf),
                   ('vfpu_h2f', 0x3C00, one), ('vfpu_f2h', 0x477FFFFF, 0x7BFF)]
        calls += '\n' + '\n'.join(f'    printf("%08X\\n", {f}({vfpu.hexu(a)}));' for f, a, _ in singles)
        got = run_cxx(f'#include <stdio.h>\n#include "psp/vfpu_ops.h"\nint main()\n{{\n{calls}\n}}\n')
        self.assertEqual(got, [f'{w:08X}' for *_, w in checks] + [f'{w:08X}' for *_, w in singles])


if __name__ == '__main__':
    unittest.main()
