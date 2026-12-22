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

    def test_small_data(self):
        f = m.Rpx(sda=m.DATA + 0x8000, sda2=0x8000)
        text = f.text([m.lwz(3, 0, 13), m.BLR])
        f.data(b'\0' * 0x20)
        f.relocate(text, 0, f.symbol('small', m.DATA + 0x10, 2), m.SDA21)
        linked = rpx.link([rpx.Module(f.build(), 'g.rpx')])
        self.assertEqual(linked.sda_base, 0x10008000)
        self.assertEqual(words(linked, 0x02000000), [m.lwz(3, 0x10 - 0x8000, 13)])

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
