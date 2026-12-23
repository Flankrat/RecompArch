# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/n3ds/pica_shader.py: reading SHBIN files, decoding, following the shader unit's paths, the C++ it writes.
The comparison with Azahar's interpreter itself is tools/n3ds_test/pica_shader_check (needs the Azahar copy).

  python -m unittest tools.tests.test_n3ds_pica_shader      (from the repo root)
"""
import contextlib
import io
import os
import random
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'n3ds'))
import pica_random as pr        # noqa: E402
import pica_shader as ps        # noqa: E402

END = pr.flow('end')
ADD = pr.arith('add', 0x10, 0x00, 0x01, 0, 0)       # r0 = v0 + v1


class Reading(unittest.TestCase):
    def test_round_trip(self):
        code, descs = [ADD, pr.arith('mov', 0, 0x10, 0, 0, 1), END], [0x0000036F, 0x12345678]
        prog = ps.parse_dvlb(pr.build_dvlb(code, descs, [(0, 0, 2), (1, 1, 2)]))
        self.assertEqual(prog.code, code)
        self.assertEqual(prog.opdescs, descs)
        self.assertEqual(prog.entries, [(0, 0, 2), (1, 1, 2)])

    def test_found_inside_other_bytes_and_merged(self):
        blob = pr.build_dvlb([ADD, END], [0xF], [(0, 0, 1)])
        data = b'junkDVLBxx' + blob + b'\0' * 3 + blob
        progs = ps.scan_bytes(data, 'code.bin')
        self.assertEqual(len(progs), 2)
        self.assertEqual(progs[0].where, 'code.bin+0xa')
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, 'a.bin'), 'wb') as fh:
                fh.write(data)
            self.assertEqual(len(ps.scan_paths([d])), 1)     # the same program once

    def test_bad_files(self):
        good = pr.build_dvlb([ADD, END], [0xF], [(0, 0, 1)])
        for bad in (good[:20], good.replace(b'DVLP', b'XXXX'), good.replace(b'DVLE', b'XXXX')):
            with self.assertRaises(ps.ShaderFileError):
                ps.parse_dvlb(bad)
        self.assertEqual(ps.scan_bytes(good[:30]), [])


class Decoding(unittest.TestCase):
    def test_fields(self):
        i = ps.Instr(pr.arith('dp4', 0x13, 0x45, 0x0A, 2, 0x55))
        self.assertEqual((i.op, i.dest, i.src1, i.src2, i.idx, i.desc), ('dp4', 0x13, 0x45, 0x0A, 2, 0x55))
        i = ps.Instr(pr.arith('sgei', 0x02, 0x1F, 0x7E, 3, 7))     # inverted: 7-bit register second
        self.assertEqual((i.op, i.src1, i.src2, i.idx), ('sgei', 0x1F, 0x7E, 3))
        i = ps.Instr(pr.mad(False, 5, 0x11, 0x60, 0x03, 1, 31))
        self.assertEqual((i.op, i.dest, i.src1, i.src2, i.src3, i.idx, i.desc), ('mad', 5, 0x11, 0x60, 0x03, 1, 31))
        i = ps.Instr(pr.mad(True, 5, 0x11, 0x03, 0x60, 1, 2))
        self.assertEqual((i.op, i.src2, i.src3), ('madi', 0x03, 0x60))
        i = ps.Instr(pr.cmp(5, 2, 0x20, 0x01, 0, 3))                # X's top bit lands in the opcode
        self.assertEqual((i.op, i.raw, i.cmp_x, i.cmp_y), ('cmp', 0x2F, 5, 2))
        i = ps.Instr(pr.flow('ifc', 300, 7, refx=1, refy=0, cond=2))
        self.assertEqual((i.op, i.dst, i.num, i.refx, i.refy, i.cond_op), ('ifc', 300, 7, 1, 0, 2))
        i = ps.Instr(pr.uflow('loop', 3, 40))
        self.assertEqual((i.op, i.int_id, i.dst), ('loop', 3, 40))

    def test_refusals(self):
        self.assertIn('only logs', ps.Instr(0x04 << 26).refusal())               # DST
        self.assertIn('unknown opcode', ps.Instr(0x10 << 26).refusal())
        self.assertIn('unknown comparison', ps.Instr(pr.cmp(6, 0, 0, 0, 0, 0)).refusal())
        self.assertIsNone(ps.Instr(ADD).refusal())
        self.assertEqual(ps.fetch([ADD], 5000).op, 'end')                         # from 4095 on: END
        self.assertIsNone(ps.fetch([ADD], 1))


class Paths(unittest.TestCase):
    def test_straight_and_refused(self):
        self.assertEqual(ps.explore([ADD, ADD, END], [0]), ({0, 1, 2}, None))
        pcs, why = ps.explore([ADD, ADD], [0])                    # runs into the words after the program
        self.assertIn("past the program's end", why)
        _, why = ps.explore([0x07 << 26, END], [0])
        self.assertIn('lit', why)

    def test_subroutine_after_end_is_reached_only_by_call(self):
        # 0: call 3,2   1: add   2: end   3: add   4: add   (a path past 4 would need the call not to return)
        code = [pr.flow('call', 3, 2), ADD, END, ADD, ADD]
        self.assertEqual(ps.explore(code, [0]), ({0, 1, 2, 3, 4}, None))
        # entering the subroutine without the call falls off the end: refused
        self.assertIsNotNone(ps.explore(code, [3])[1])

    def test_circular_stack(self):
        self.assertEqual(ps._push((1, 2, 3, 4), 5, 4), (2, 3, 4, 5))
        self.assertEqual(ps._push((1,), 2, 4), (1, 2))

    def test_four_calls_ending_together(self):
        calls = tuple((10, r) for r in (1, 2, 3, 4))              # four scopes end at 10
        out = ps._after(9, 9, False, calls, (), ())
        # three pops move to their return addresses (4, 3, 2), the fourth pops without moving: pc stays 2...
        # ...but each later pop compares with the address just taken, so only the first matches 10
        self.assertEqual(out, [(4, calls[:-1], (), ())])
        same = tuple((10, 10) for _ in range(4))                  # return addresses equal to the end: all four pop
        self.assertEqual(ps._after(9, 9, False, same, (), ()), [(10, (), (), ())])

    def test_call_end_on_if_else(self):
        # both scopes end after word 3: the CALL's return address (1) comes first, the IF compares with 4 all the same
        self.assertEqual(ps._after(3, 1, False, ((4, 1),), ((4, 5),), ()), [(5, (), (), ())])
        # the IF's else equals the return address only: it doesn't end here
        self.assertEqual(ps._after(3, 1, False, ((4, 1),), ((1, 5),), ()), [(1, (), ((1, 5),), ())])
        code = pr.HAND['call_end_is_else']
        self.assertEqual(ps.explore(code, [0]), ({0, 2, 3, 4, 5, 6}, None))     # never back to 1
        self.assertIn(3, ps.checked_after(code, {0, 2, 3, 4, 5, 6}))

    def test_random_programs_have_that_case(self):
        found = 0
        for seed in range(60):
            g = pr.Gen(random.Random(seed))
            code, _ = g.program()
            ins = [ps.Instr(w) for w in code]
            elses = {i.dst for i in ins if i.op in ('ifu', 'ifc')}
            found += any(i.op in ('call', 'callc', 'callu') and i.dst + i.num in elses for i in ins)
        self.assertGreaterEqual(found, 5)

    def test_unreachable_words(self):
        self.assertEqual(ps.explore(pr.HAND['unreachable_words'], [0]), ({0, 1, 2}, None))

    def test_loop_both_ways(self):
        out = ps._after(5, 6, False, (), (), ((3, 6),))
        self.assertEqual(sorted(out), [(3, (), (), ((3, 6),)), (6, (), (), ())])
        self.assertEqual(ps._after(4, 5, True, (), (), ((3, 6),)), [(6, (), (), ())])   # BREAK: out only

    def test_checked_after(self):
        code = [pr.uflow('loop', 0, 2), ADD, ADD, ADD, END]
        pcs, _ = ps.explore(code, [0])
        self.assertEqual(ps.checked_after(code, pcs), {2})


class Output(unittest.TestCase):
    def test_cpp_shape(self):
        code = [pr.uflow('ifu', 1, 3, 1), ADD, ADD, pr.flow('nop'), pr.flow('call', 6, 1), END, ADD]
        text, report = ps.emit_file([ps.Program(code, [0x36F], [(0, 0, 5)], 'x.shbin+0x0')])
        self.assertEqual(report[0][1], None)
        self.assertIn('static bool P0(', text)
        self.assertIn('st.ifs.push_back({3, 4})', text)
        self.assertIn('st.calls.push_back({7, 5})', text)
        self.assertIn('extern const std::size_t kShaderCount = 1;', text)
        self.assertIn('Rt::After(st, state, 2, pc, brk)', text)          # after the IF body's last instruction

    def test_false_only_before_anything_ran(self):
        # the fallback engine gets the state when a function says false: that may only be the entry check
        text, _ = ps.emit_program(ps.Program(pr.HAND['call_end_is_else'], [pr.PLAIN], [(0, 0, 6)]), 'P')
        self.assertEqual(text.count('return false'), 1)
        self.assertLess(text.index('return false'), text.index('dispatch:'))
        self.assertIn('Rt::NotReachable(pc);', text)

    def test_refused_program_not_in_table(self):
        text, report = ps.emit_file([ps.Program([ADD], [0], [(0, 0, 0)], 'bad')])
        self.assertIn('past', report[0][1])
        self.assertIn('kShaderCount = 0', text)

    def test_descriptor_past_table_padded(self):
        code = [pr.arith('mov', 0, 0x10, 0, 0, 9), END]
        text, _ = ps.emit_file([ps.Program(code, [1, 2], [(0, 0, 1)], 'p')])
        self.assertIn('static const u32 P0_desc[] = {0x00000001, 0x00000002' + ', 0x00000000' * 8 + '};', text)
        self.assertIn('static const u16 P0_used_desc[] = {9};', text)

    def test_random_programs_compile(self):
        refused = 0
        for seed in range(60):
            code, descs, entries = pr.random_program(seed)
            prog = ps.parse_dvlb(pr.build_dvlb(code, descs, entries))
            text, info = ps.emit_program(prog, 'P')
            refused += text is None
        self.assertLessEqual(refused, 3)

    def test_help(self):
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(ps.main(['--help']), 0)
        self.assertIn('pica_shader.py compile', out.getvalue())


if __name__ == '__main__':
    unittest.main()
