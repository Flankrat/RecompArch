# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/rpx.py (Wii U program files and their linking) on files made by make_rpx.py: no
game data, no system files.

  python -m unittest discover -s tools/tests -p test_rpx.py -v
"""
import contextlib
import io
import json
import os
import struct
import sys
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
import make_rpx as m                                    # noqa: E402
import rpx                                              # noqa: E402


def words(linked, address, count=1):
    for start, data, _ in linked.segments():
        if start <= address < start + len(data):
            return list(struct.unpack_from(f'>{count}I', data, address - start))
    raise AssertionError(f'nothing at {address:08X}')


def program(**kw):
    """A program with every kind of reference: its own data and code, a system function and data
    item, and a function and data item of the game's own library `helper`."""
    f = m.Rpx(code_offset=0x40, **kw)
    text = f.text([m.lis(3, 0), m.addi(3, 3, 0), m.lis(4, 0), m.lwz(4, 0, 4), m.bl(), m.bl(), m.b(0), m.BLR])
    data = f.data(b'\0' * 8 + b'made-up data that is long enough to be packed\0\0\0')
    f.bss(0x100, m.DATA + 0x8000)
    own = f.symbol('table', m.DATA + 0x8010, 3)
    start = f.symbol('start', m.TEXT, text, 2)
    f.relocate(text, 2, own, m.HA, 0x7FF0)
    f.relocate(text, 6, own, m.LO, 0x7FF0)
    report, = f.imports('coreinit', ['OSReport'])
    alloc, = f.imports('coreinit', ['MEMAllocFromDefaultHeap'], functions=False)
    help_, = f.imports('helper.rpl', ['Help'])
    value, = f.imports('helper', ['g_value'], functions=False)
    f.relocate(text, 10, alloc, m.HA)
    f.relocate(text, 14, alloc, m.LO)
    f.relocate(text, 16, report, m.REL24)
    f.relocate(text, 20, help_, m.REL24)
    f.relocate(text, 24, start, m.REL24, 0x1C)
    f.relocate(data, 0, start, m.ADDR32, 4)
    f.relocate(data, 4, value, m.ADDR32)
    return f


def helper(relocated=True):
    f = m.Rpx(program=False)
    text = f.text([m.lis(3, 0), m.lwz(3, 0, 3), m.BLR])
    data = f.data(b'\0\0\0\x2A' * 4)
    f.exports({'Help': (text, m.TEXT)}, relocated=relocated)
    f.exports({'g_value': (data, m.DATA + 8)}, functions=False, relocated=relocated)
    value = f.symbol('g_value', m.DATA + 8, data, 1)
    f.relocate(text, 2, value, m.HA)
    f.relocate(text, 6, value, m.LO)
    return f


def link(*extra, **kw):
    return rpx.link([rpx.Module(program().build(), 'code/Game.rpx'), rpx.Module(helper().build(), 'helper.rpl'), *extra], **kw)


class ReadingTest(unittest.TestCase):
    def test_sections_are_unpacked(self):
        module = rpx.Module(program().build(), 'code/Game.rpx')
        self.assertEqual(module.name, 'game')
        self.assertTrue(module.is_program)
        self.assertEqual(module.problems, [])
        self.assertIn(b'long enough to be packed', module.sections[2].data)
        self.assertEqual([s.name for s in module.sections[1:4]], ['.text', '.data', '.bss'])
        self.assertEqual({(i.library, i.is_data) for i in module.imports},
                         {('coreinit', False), ('coreinit', True), ('helper', False), ('helper', True)})

    def test_a_wrong_checksum_is_noted_not_refused(self):
        module = rpx.Module(program().build(damage_crc=True), 'x.rpx')
        self.assertEqual(module.problems, ['section 1 .text differs from its checksum'])

    def test_files_that_are_not_programs(self):
        good = program().build()
        other = bytearray(good)
        other[7:9] = b'\0\0'     # an ordinary PowerPC ELF file
        for bad, message in ((b'', 'no ELF header'), (b'\x51' * 400, 'encrypted'), (bytes(other), 'not one of the Wii U'),
                             (good[:0x20], 'past the end'), (good[:0x200], 'past the end')):
            with self.assertRaisesRegex(rpx.RpxError, message):
                rpx.Module(bad, 'bad.rpx')

    def test_a_small_file_cannot_ask_for_all_memory(self):
        f = program()
        for _ in range(2):
            f.bss(0x1F000000, 0x20000000)
        with self.assertRaisesRegex(rpx.RpxError, 'impossibly large'):
            rpx.Module(f.build(), 'g.rpx')
        f = program()
        f.bss(0x100, m.DATA + 0x80F0)          # (its own .bss lies at 0x8000 to 0x8100)
        with self.assertRaisesRegex(rpx.RpxError, 'on top of each other'):
            rpx.Module(f.build(), 'g.rpx')
        half = m.Rpx(program=False)
        half.text([m.BLR])
        half.bss(0x18000000, m.DATA)
        with self.assertRaisesRegex(rpx.RpxError, 'impossibly large'):
            link(*(rpx.Module(half.build(), f'{n}.rpl') for n in 'ab'))

    def test_many_entries_with_one_long_name(self):
        # A few kilobytes in the file: each entry gets its own copy of the name, so the copies count
        long_name = b'n' * (1 << 20) + b'\0'

        def small():
            made = m.Rpx()
            made.text([m.BLR])
            return made

        def symbols(count):
            made = small()
            names = made.section('.names', m.STRTAB, 0, 0, b'\0' + long_name)
            entries = struct.pack('>3I2BH', 1, 0, 0, 0, 0, 0) * count
            made.sections.append(('.many', m.SYMTAB, 0, 0, entries, names, 0, len(entries)))
            return made.build()

        def exports(count):
            made = small()
            made._table('.fexports', m.EXPORTS, m.EXEC, struct.pack('>2I', count, 0) + struct.pack('>2I', m.TEXT, 8 + 8 * count) * count + long_name)
            return made.build()

        def sections(count):
            made = small()
            first = len(made.sections)
            for k in range(count):
                made.section(long_name[:-1].decode() if not k else f'.{k}', m.STRTAB, 0, 0, b'\0')
            data = bytearray(made.build())
            name = data[0x40 + 0x28 * first:][:4]
            for k in range(count):
                data[0x40 + 0x28 * (first + k):0x44 + 0x28 * (first + k)] = name
            return bytes(data)
        with mock.patch.object(rpx, 'MAX_SIZE', 16 << 20):
            for make in (symbols, exports, sections):
                with self.subTest(make.__name__):
                    self.assertLess(len(make(40)), 20000)
                    rpx.link([rpx.Module(make(2), 'game.rpx')])
                    with self.assertRaisesRegex(rpx.RpxError, 'impossibly large'):
                        rpx.link([rpx.Module(make(40), 'game.rpx')])

    def test_packed_sections_have_the_size_they_say(self):
        good = program().build()
        at = 0x40 + 0x28 * 2 + 0x10                      # .data: its place in the file
        offset = struct.unpack_from('>I', good, at)[0]
        size = struct.unpack_from('>I', good, offset)[0]
        for wrong in (size - 1, size + 1, 1 << 30):
            bad = bytearray(good)
            struct.pack_into('>I', bad, offset, wrong)
            with self.assertRaisesRegex(rpx.RpxError, 'another size|impossibly large'):
                rpx.Module(bytes(bad), 'g.rpx')

    def test_damaged_files_give_an_error_not_a_crash(self):
        """Every word of the header and the section table broken in turn: a clear refusal or a
        module, never another exception (a player's bad dump must not look like our bug)."""
        good = program().build()
        for at in range(0, 0x40 + 0x28 * 16, 4):
            for value in (0, 0xFFFFFFFF, 0x7FFFFFF0):
                bad = bytearray(good)
                struct.pack_into('>I', bad, at, value)
                try:
                    rpx.link([rpx.Module(bytes(bad), 'g.rpx'), rpx.Module(helper().build(), 'helper.rpl')])
                except rpx.RpxError:
                    pass


class LinkingTest(unittest.TestCase):
    def setUp(self):
        self.linked = link()
        self.game, self.helper = self.linked.modules

    def test_places(self):
        self.assertEqual(self.game.code, (0x02000040, 0x02000060))   # (the file's room before the code)
        self.assertEqual(self.helper.code[0], 0x02002000)            # next page, one page left free
        self.assertEqual(self.game.data, (0x10000000, 0x10008100))
        self.assertEqual(self.game.entry, 0x02000040)
        self.assertEqual(self.linked.problems, [])

    def test_own_addresses(self):
        # 0x10008010 + 0x7FF0 = 0x10010000: the low half is 0, no carry
        self.assertEqual(words(self.linked, 0x02000040, 2), [m.lis(3, 0x1001), m.addi(3, 3, 0)])
        self.assertEqual(words(self.linked, 0x10000000), [0x02000044])

    def test_high_half_carries(self):
        f = m.Rpx()
        text = f.text([m.lis(3, 0), m.addi(3, 3, 0), m.BLR])
        f.data(b'\0' * 0x9004)
        far = f.symbol('far', m.DATA + 0x9000, 2)
        f.relocate(text, 2, far, m.HA)
        f.relocate(text, 6, far, m.LO)
        linked = rpx.link([rpx.Module(f.build(), 'g.rpx')])
        self.assertEqual(words(linked, 0x02000000, 2), [m.lis(3, 0x1001), m.addi(3, 3, -0x7000)])

    def test_system_function(self):
        report = self.linked.imported_functions['coreinit', 'OSReport']
        self.assertEqual(report.address, rpx.STUB_BASE)
        self.assertEqual(words(self.linked, report.address, 2), [1 << 26 | report.number, m.BLR])
        self.assertEqual(words(self.linked, 0x02000050), [m.bl(report.address - 0x02000050)])

    def test_system_data(self):
        slot = self.linked.imported_data['coreinit', 'MEMAllocFromDefaultHeap'].address
        self.assertEqual(slot, rpx.SYSTEM_DATA_BASE)
        self.assertEqual(words(self.linked, 0x02000048, 2), [m.lis(4, slot >> 16), m.lwz(4, slot & 0xFFFF, 4)])

    def test_the_games_own_library(self):
        self.assertEqual(self.helper.functions, {'Help': 0x02002000})
        self.assertEqual(words(self.linked, 0x02000054), [m.bl(0x02002000 - 0x02000054)])
        self.assertEqual(words(self.linked, 0x10000004), [self.helper.data[0] + 8])
        self.assertEqual(words(self.linked, self.helper.data[0] + 8), [0x2A])

    def test_branch_with_an_addend(self):
        self.assertEqual(words(self.linked, 0x02000058), [m.b(4)])

    def test_exports_without_relocations(self):
        linked = rpx.link([rpx.Module(program().build(), 'g.rpx'), rpx.Module(helper(relocated=False).build(), 'helper.rpl')])
        self.assertEqual(linked.by_name['helper'].functions, {'Help': 0x02002000})

    def test_far_library(self):
        """A library out of a branch's reach is called through a jump below 0x02000000, and a far
        module calls a system function's stub directly."""
        linked = link(place_code={'helper': 0x0A000000})
        (jump, target), = linked.far_jumps.items()
        self.assertEqual(target, 0x0A000000)
        self.assertEqual(words(linked, 0x02000054), [m.bl(jump) | 2])
        self.assertEqual(words(linked, jump, 4), [m.lis(11, 0x0A00), m.addi(11, 11, 0), m.mtctr(11), m.BCTR])
        far = link(place_code={'game': 0x0A000000})
        self.assertEqual(words(far, 0x0A000050), [m.bl(rpx.STUB_BASE) | 2])

    def test_missing_import_is_listed(self):
        f = helper()
        f.imports('game', ['NotThere'])
        symbol = len(f.symbols) - 1
        f.relocate(1, 0, symbol, m.ADDR32)
        linked = rpx.link([rpx.Module(program().build(), 'game.rpx'), rpx.Module(f.build(), 'helper.rpl')])
        self.assertEqual(linked.missing, [('helper', 'game', 'NotThere')])

    def test_library_loaded_while_running(self):
        """Its data moves: the instructions with a piece of its address are listed, the program's
        own are not."""
        linked = link(floating=('helper',))
        self.assertEqual(linked.dyn, {0x02002000: 'imm', 0x02002004: 'imm'})
        self.assertEqual(self.linked.dyn, {})

    def test_the_end_of_moving_data_moves_too(self):
        """for (p = begin; p != end; p++): `end` lies outside the data, `begin - 4` too."""
        f = m.Rpx(program=False)
        text = f.text([m.lis(3, 0), m.addi(3, 3, 0), m.lis(4, 0), m.addi(4, 4, 0), m.lis(5, 0), m.addi(5, 5, 0), m.BLR])
        data, table = f.data(b'\0' * 0x40), f.constants(b'\1' * 0x20)
        begin, constant = f.symbol('', m.DATA, data), f.symbol('', m.RODATA, table)
        for at, symbol, addend in ((0, begin, 0x40), (8, begin, -4), (16, constant, 4)):
            f.relocate(text, at + 2, symbol, m.HA, addend)
            f.relocate(text, at + 6, symbol, m.LO, addend)
        f.relocate(text, 24, begin, m.ADDR32)            # (nothing can read that again)
        linked = link(rpx.Module(f.build(), 'late.rpl'), floating=('late',))
        start = linked.by_name['late'].code[0]
        self.assertEqual(linked.dyn, {start + 4 * k: 'imm' for k in range(6)})
        self.assertRegex(linked.problems[-1], f'{start + 24:08X} holds an address of data that moves')

    def test_parts_of_an_address(self):
        f = m.Rpx()
        text = f.text([m.lis(3, 0)] * 5 + [m.BLR])
        there = f.symbol('', m.DATA + 0x9000, f.data(b'\0' * 0x9004))
        for k, kind in enumerate((m.HI, m.HA, m.REL16_HA, m.REL16_HI, m.REL16_LO)):
            f.relocate(text, 4 * k + 2, there, kind)
        linked = rpx.link([rpx.Module(f.build(), 'g.rpx')])
        # 0x10009000, and seen from the third to fifth instruction's half: 0x0E008FF6, F2, EE
        self.assertEqual([w & 0xFFFF for w in words(linked, 0x02000000, 5)], [0x1000, 0x1001, 0x0E01, 0x0E00, 0x8FEE])

    def test_how_far_a_branch_reaches(self):
        def branch(kind, distance):
            f = m.Rpx()
            back = max(0, -distance)
            text = f.text([m.BLR] * (back // 4) + [m.beq(0) if kind == m.REL14 else m.b(0), m.BLR])
            f.relocate(text, back, f.symbol('', m.TEXT + back, text), kind, distance)
            linked = rpx.link([rpx.Module(f.build(), 'g.rpx')])
            return words(linked, 0x02000000 + back)[0], linked.far_jumps
        self.assertEqual(branch(m.REL14, 0x7FFC), (m.beq(0x7FFC), {}))
        self.assertEqual(branch(m.REL14, -0x8000), (m.beq(-0x8000), {}))
        for distance in (0x8000, -0x8004):
            with self.assertRaisesRegex(rpx.RpxError, 'cannot reach'):
                branch(m.REL14, distance)
        self.assertEqual(branch(m.REL24, 0x1FFFFFC), (m.b(0x1FFFFFC), {}))
        self.assertEqual(branch(m.REL24, 0x2000000)[1], {rpx.STUB_BASE: 0x04000000})
        with self.assertRaisesRegex(rpx.RpxError, 'not an instruction'):
            branch(m.REL24, 0x102)

    def test_thread_variables(self):
        """A module's number (from 1) and the place in its part, not an address."""
        f = m.Rpx()
        f.text([m.BLR])
        data = f.data(b'\0' * 8)
        part = f.section('.tdata', m.PROGBITS, m.ALLOC | m.WRITE | m.TLS, m.DATA + 0x100, b'\5' * 16)
        variable = f.symbol('v', 12, part, 6)
        f.relocate(data, 0, variable, m.DTPMOD32)
        f.relocate(data, 4, variable, m.DTPREL32)
        linked = rpx.link([rpx.Module(f.build(), 'g.rpx')])
        self.assertEqual(words(linked, 0x10000000, 2), [1, 12])

    def test_thread_variables_of_a_library(self):
        """The library's sections are moved; the variable's place in its part isn't."""
        f = m.Rpx(program=False)
        f.text([m.BLR])
        data = f.data(b'\0' * 8)
        part = f.section('.tdata', m.PROGBITS, m.ALLOC | m.WRITE | m.TLS, m.DATA + 0x100, b'\5' * 16)
        variable = f.symbol('v', 12, part, 6)
        f.relocate(data, 0, variable, m.DTPMOD32)
        f.relocate(data, 4, variable, m.DTPREL32)
        linked = rpx.link([rpx.Module(program().build(), 'g.rpx'), rpx.Module(f.build(), 'other.rpl')])
        other = linked.by_name['other']
        self.assertGreater(other.data[0], m.DATA + 0x100)
        self.assertEqual(words(linked, other.data[0], 2), [2, 12])

    def test_the_ends_of_the_memory_areas(self):
        """Up to the last word, and not past it: what lies behind belongs to something else."""
        def code_at(address):
            f = m.Rpx()
            f.text([m.BLR] * 4)
            f.data(b'\0' * 4)
            return rpx.link([rpx.Module(f.build(), 'g.rpx')], place_code={'g': address})
        self.assertEqual(code_at(rpx.CODE_END - 16).modules[0].code[1], rpx.CODE_END)
        for address in (rpx.CODE_END - 12, rpx.CODE_END):
            with self.assertRaisesRegex(rpx.RpxError, 'does not fit'):
                code_at(address)
        # the stubs of system functions: two words each
        for room, fits in ((4, True), (3, False)):
            f = m.Rpx()
            text = f.text([m.bl(), m.bl(), m.BLR])
            for k, symbol in enumerate(f.imports('coreinit', ['a', 'b'])):
                f.relocate(text, 4 * k, symbol, m.REL24)
            with mock.patch.object(rpx, 'STUB_END', rpx.STUB_BASE + 4 * room):
                if fits:
                    self.assertEqual(len(rpx.link([rpx.Module(f.build(), 'g.rpx')]).low_code), 16)
                else:
                    with self.assertRaisesRegex(rpx.RpxError, 'too many system functions'):
                        rpx.link([rpx.Module(f.build(), 'g.rpx')])

    def test_no_small_data(self):
        """Both bases 0x8000 means that there is none, which is nothing to complain about."""
        f = m.Rpx(sda=0x8000, sda2=0x8000)
        f.text([m.BLR])
        linked = rpx.link([rpx.Module(f.build(), 'g.rpx')])
        self.assertEqual((linked.sda_base, linked.sda2_base, linked.problems), (0, 0, []))

    def test_room_for_system_data(self):
        f = m.Rpx()
        text = f.text([m.BLR])
        for k, symbol in enumerate(f.imports('coreinit', ['a', 'b'], functions=False)):
            f.relocate(f.data(b'\0' * 4, m.DATA + 0x100 * k), 0, symbol, m.ADDR32)
        self.assertEqual(text, 1)
        items = rpx.link([rpx.Module(f.build(), 'g.rpx')]).imported_data
        self.assertEqual(items['coreinit', 'b'].address - items['coreinit', 'a'].address, 0x800)

    def test_small_data(self):
        f = m.Rpx(sda=m.DATA + 0x8000, sda2=0x8000)
        text = f.text([m.lwz(3, 0, 13), m.BLR])
        f.data(b'\0' * 0x20)
        f.relocate(text, 0, f.symbol('small', m.DATA + 0x10, 2), m.SDA21)
        linked = rpx.link([rpx.Module(f.build(), 'g.rpx')])
        self.assertEqual(linked.sda_base, 0x10008000)
        self.assertEqual(words(linked, 0x02000000), [m.lwz(3, 0x10 - 0x8000, 13)])

    def test_small_data_bases(self):
        def linked(sda, sda2, register, offset, size=0x20):
            f = m.Rpx(sda=sda, sda2=sda2)
            text = f.text([m.lwz(3, 0, register), m.BLR])
            f.relocate(text, 0, f.symbol('', m.DATA + offset, f.data(b'\0' * size)), m.SDA21)
            return rpx.link([rpx.Module(f.build(), 'g.rpx')])
        two = linked(m.DATA + 0x8000, m.DATA + 0x8010, 2, 0x18)
        self.assertEqual(words(two, 0x02000000), [m.lwz(3, 0x18 - 0x8010, 2)])
        # right after the last section: an empty small-data area
        self.assertEqual(linked(m.DATA + 0x8020, m.DATA + 0x8000, 13, 0).sda_base, 0x10008020)
        nowhere = linked(m.DATA + 0x9020, m.DATA + 0x8000, 2, 0)
        self.assertEqual((nowhere.sda_base, len(nowhere.problems)), (0, 1))
        self.assertEqual((linked(0x8000, 0x8000, 13, 0).sda_base, linked(0x8000, 0x8000, 13, 0).sda2_base), (0, 0))
        far = linked(m.DATA + 0x8000, 0x8000, 13, 0x10020, 0x10100)
        self.assertRegex(far.problems[-1], 'small data at 10010020 is out of reach of 02000000')

    def test_order_of_libraries(self):
        def library(name, *wants):
            f = m.Rpx(program=False)
            f.text([m.BLR])
            for w in wants:
                f.imports(w, ['x'])
            return rpx.Module(f.build(), name + '.rpl')
        order, late = rpx.load_order(rpx.Module(program().build(), 'g.rpx'),
                                     [library('zeta'), library('alpha'), library('helper', 'deep'), library('deep')])
        self.assertEqual([x.name for x in order], ['g', 'helper', 'deep', 'alpha', 'zeta'])
        self.assertEqual(late, {'alpha', 'zeta'})

    def test_unknown_relocation_is_refused(self):
        f = program()
        f.relocate(1, 0, 1, 99)
        with self.assertRaisesRegex(rpx.RpxError, 'unknown relocation type 99'):
            rpx.link([rpx.Module(f.build(), 'g.rpx')])


class FolderTest(unittest.TestCase):
    def test_folder_and_report(self):
        late = m.Rpx(program=False)
        late.text([m.BLR])
        with tempfile.TemporaryDirectory() as folder:
            for name, f in (('Game.rpx', program()), ('Helper.rpl', helper()), ('dlc.rpl', late)):
                with open(os.path.join(folder, name), 'wb') as out:
                    out.write(f.build())
            printed = io.StringIO()
            with contextlib.redirect_stdout(printed):
                rpx.main([folder, '--json', os.path.join(folder, 'r.json')])
            with open(os.path.join(folder, 'r.json'), encoding='utf-8') as written:
                report = json.load(written)
        self.assertEqual([(p['name'], p['loaded_while_running']) for p in report['modules']],
                         [('game', False), ('helper', False), ('dlc', True)])
        self.assertEqual(report['system_functions'], {'coreinit': ['OSReport']})
        self.assertIn('coreinit: 1 functions', printed.getvalue())


if __name__ == '__main__':
    unittest.main()
