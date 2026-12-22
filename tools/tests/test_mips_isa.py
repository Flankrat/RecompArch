# SPDX-License-Identifier: GPL-3.0-or-later
"""The MIPS instruction table (tools/mips/isa.py) and the code finder (flow.py) on hand-made code.

  python -m unittest discover -s tools/tests -p test_mips_isa.py
"""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from mips import emit, flow, isa                 # noqa: E402


def program(words, base=0x80010000, entries=None, **kw):
    return flow.Program(isa.R3000A, [flow.Piece(base, struct.pack(f'<{len(words)}I', *words))],
                        entries or [base]).find(**kw)


class Table(unittest.TestCase):
    def test_no_word_means_two_things(self):
        for v in isa.VARIANTS.values():
            self.assertEqual(isa.check_table(v), [], v.name)

    def test_more_exact_row_wins(self):
        rotr = isa.Row('rotr', 0xFFE0003F, 0x00200002, 'd,t,sa', needs=['ROTR'])
        v = isa.Variant('test', ['ROTR'], isa.ROWS + [rotr])
        self.assertEqual(isa.check_table(v), [])
        self.assertEqual(isa.decode(0x00210842, v).op, 'rotr')
        self.assertEqual(isa.decode(0x00010842, v).op, 'srl')
        clash = isa.Row('clash', 0xFC00003F, 0x00000002, 'd,t,sa')
        self.assertEqual(len(isa.check_table(isa.Variant('bad', [], isa.ROWS + [clash]))), 1)

    def test_operands(self):
        i = isa.decode(0x8FBF0010, isa.R3000A, 0x80010000)            # lw ra, 16(sp)
        self.assertEqual((i.op, i.rs, i.rt, i.imm, i.reads, i.writes, i.delayed), ('lw', 29, 31, 16, 1 << 29, 0, 1 << 31))
        i = isa.decode(0x1000FFFF, isa.R3000A, 0x80010000)            # beq zero, zero, itself
        self.assertEqual((i.flow, i.target, i.reads, i.has_slot), ('branch', 0x80010000, 0, True))
        i = isa.decode(0x0C004008, isa.R3000A, 0x80010000)
        self.assertEqual((i.op, i.target, i.writes), ('jal', 0x80010020, 1 << 31))
        i = isa.decode(0x24020005, isa.R3000A)                        # li v0, 5: register 0 is never "read"
        self.assertEqual((i.reads, i.writes), (0, 4))
        i = isa.decode(0x00001025, isa.R3000A)
        self.assertEqual(i.reads, 0)
        self.assertTrue(isa.decode(0x88A30003, isa.R3000A).merges)    # lwl

    def test_r3000_reads_part_of_the_rt_field(self):
        names = [isa.decode(1 << 26 | rt << 16, isa.R3000A).op for rt in range(32)]
        self.assertEqual(names, [('bltzal', 'bgezal')[rt & 1] if rt & 0x1E == 0x10 else ('bltz', 'bgez')[rt & 1]
                                 for rt in range(32)])

    def test_geometry_only_where_there_is_one(self):
        self.assertEqual(isa.decode(0x4A180001, isa.R3000A).op, 'cop2')
        self.assertIsNone(isa.decode(0x4A180001, isa.R3000A_IOP))
        self.assertIsNone(isa.decode(0x70000000, isa.R3000A))         # MIPS32's own: not here


class Flow(unittest.TestCase):
    def test_cases_of_a_switch_that_only_its_table_leads_to(self):
        # the table's address comes from the stack, so the jump doesn't tell where it is
        words = [0x8FA20010, 0, 0x00400008, 0,                    # lw v0, 16(sp) / jr v0
                 0x24020001, 0x10000003, 0, 0x24020002, 0,        # case 0: b to the end; case 1 at +1C
                 0x03E00008, 0, 0x80010010, 0x8001001C, 0x80010024]
        p = program(words)
        self.assertEqual([f.start for f in p.functions], [0x80010000])
        self.assertLessEqual({0x80010010, 0x8001001C, 0x80010024}, set(p.functions[0].blocks))
        # without such a jump they are functions of their own
        words[2:4] = [0x03E00008, 0]
        self.assertEqual([f.start for f in program(words).functions], [0x80010000, 0x80010010, 0x8001001C])

    def test_a_table_s_address_built_with_addiu(self):
        # lui v0 / addiu v0, v0, 0x20 / sll at, a0, 2 / addu v0, v0, at / lw v0, 0(v0) / nop / jr v0 / nop; the table at +20
        p = program([0x3C028001, 0x24420020, 0x00040880, 0x00411021, 0x8C420000, 0, 0x00400008, 0,
                     0x80010028, 0x80010030, 0x24020001, 0x03E00008, 0x24020002, 0x03E00008, 0], scan=False)
        self.assertEqual([b.table for b in p.functions[0].blocks.values() if b.kind == 'jump_reg' and b.table],
                         [(0x80010028, 0x80010030)])

    def test_pointers_into_tables_of_zeros_take_no_time(self):
        # jr ra, then tables that read as code (zeros, or a small number and zeros), then a pointer to each place in them
        for filler in ([0, 0, 0, 0], [2, 0, 0, 0]):
            words = [0x03E00008, 0] + filler * 2048
            words += [0x80010008 + 16 * n for n in range(2048)]
            read = 0
            p = flow.Program(isa.R3000A, [flow.Piece(0x80010000, struct.pack(f'<{len(words)}I', *words))], [0x80010000])
            real = p.word

            def word(address):
                nonlocal read
                read += 1
                return real(address)
            p.word = word
            p.find()
            self.assertEqual([f.start for f in p.functions], [0x80010000])
            self.assertLess(read, 30 * len(words))

    def test_a_jump_in_a_jump_s_slot_is_no_start(self):
        # a function with a switch whose table isn't known; data points at a jump that has another one in its slot
        # (from a real program: finding its code never ended)
        words = [0x8FA20010, 0, 0x00400008, 0, 0x08004000, 0x08004000, 0, 0x80010010]
        p = program(words)
        self.assertEqual([(f.start, sorted(f.blocks)) for f in p.functions], [(0x80010000, [0x80010000])])

    def test_pointers_that_read_as_jr_are_data(self):
        # 0010F308 reads as `jr zero` with stray bits: a table of such words behind a return, and a pointer to it
        for word, starts in ((0x0010F308, 1), (0x00400008, 2)):
            p = program([0x03E00008, 0, word, 0, 0x80010008])
            self.assertEqual(len(p.functions), starts, hex(word))

    def test_a_branch_that_always_goes_is_a_jump(self):
        # b over data to a return; then a function without a stack frame that only a pointer in data leads to
        # (its shape is from real PlayStation 2 programs: b, slot, padding, function)
        words = [0x10000003, 0, 0xFFFFFFFF, 0xFFFFFFFF, 0x1000FFFB, 0xAFA40088, 0, 0x24020001, 0x03E00008, 0, 0x8001001C]
        p = program(words)
        self.assertEqual([f.start for f in p.functions], [0x80010000, 0x8001001C])
        self.assertEqual(p.functions[0].ranges(), [(0x80010000, 0x80010008), (0x80010010, 0x80010018)])

    def test_function_and_its_call(self):
        p = program([0x27BDFFE8, 0xAFBF0010, 0x0C004008, 0, 0x8FBF0010, 0, 0x03E00008, 0x27BD0018,
                     0x03E00008, 0x24020001])
        self.assertEqual([f.start for f in p.functions], [0x80010000, 0x80010020])
        self.assertEqual(sorted(p.functions[0].blocks), [0x80010000, 0x80010010])

    def test_jump_table(self):
        # sltiu at, a0, 3 / beqz at, end / sll v0, a0, 2 / lui at, 0x8001 / addu at, at, v0 / lw v0, 0x40(at) /
        # nop / jr v0 / nop / 3 cases / end; the table at 0x80010040
        words = [0x2C810003, 0x10200009, 0x00041080, 0x3C018001, 0x00220821, 0x8C220040, 0, 0x00400008, 0,
                 0x03E00008, 0x24020001, 0x03E00008, 0x24020002, 0, 0, 0,
                 0x80010024, 0x8001002C, 0x80010024, 0xFFFFFFFF]
        p = program(words)
        self.assertEqual(p.jump_table(0x8001001C, 2), (0x80010024, 0x8001002C, 0x80010024))
        self.assertEqual(sorted(p.functions[0].blocks), [0x80010000, 0x8001000C, 0x80010024, 0x8001002C])
        self.assertIn('switch (to)', emit.write(p)['main_code_0.c'])

    def test_functions_only_data_points_at(self):
        words = [0x03E00008, 0,                              # the start
                 0x03E00008, 0x24020005,                     # reached only through the word below
                 0x27BDFFF8, 0x03E00008, 0x27BD0008, 0,      # found by how it starts
                 0x80010008, 0x12345678]
        self.assertEqual([f.start for f in program(words).functions], [0x80010000, 0x80010008, 0x80010010])
        self.assertEqual([f.start for f in program(words, scan=False).functions], [0x80010000])

    def test_branch_in_a_delay_slot_is_left_to_the_interpreter(self):
        p = program([0x24020001, 0x10000003, 0x10000005, 0, 0, 0x03E00008, 0], scan=False)
        block = p.functions[0].blocks[0x80010000]
        self.assertEqual((block.kind, block.next, len(block.insns)), ('next', 0x80010004, 1))
        self.assertIn('s->pc = 0x80010004u;', emit.write(p)['main_code_0.c'])

    def test_blocks_belong_to_one_function(self):
        # two functions that share an ending
        p = program([0x24020001, 0x08004004, 0, 0, 0x24030001, 0x03E00008, 0,
                     0x24020002, 0x08004004, 0], entries=[0x80010000, 0x8001001C], scan=False)
        owners = [a for f in p.functions for a in f.blocks]
        self.assertEqual(len(owners), len(set(owners)))
        self.assertIn(0x80010010, p.functions[0].blocks)

    def test_same_input_same_output(self):
        words = [0x0C004004, 0, 0x03E00008, 0, 0x8C820000, 0, 0x03E00008, 0x00441021]
        self.assertEqual(emit.write(program(words)), emit.write(program(words)))


if __name__ == '__main__':
    unittest.main()
