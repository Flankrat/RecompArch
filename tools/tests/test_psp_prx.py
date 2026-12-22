# SPDX-License-Identifier: GPL-3.0-or-later
"""The PSP program reader (tools/psp/prx.py) and the package reader (pbp.py), on files made here
(psp_prx_builder.py): no game or system file is involved."""
import hashlib
import json
import os
import random
import struct
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE)

import psp_prx_builder as made_up  # noqa: E402
from psp import pbp, prx  # noqa: E402

BASE = 0x08804000


def words(*values):
    return struct.pack(f'<{len(values)}I', *values)


def small_module():
    """One segment: code that takes the address of a word, a jump, one import, one export, the info block."""
    code = words(0x3C020000, 0x24428F00, 0x0C000010, 0,          # lui/addiu: address 0x8F00 - 0x10000 (needs a carry); jal 0x40
                 0, 0, 0, 0)
    stub_at, names_at, tables_at = len(code), len(code) + 16, len(code) + 48
    stubs = words(0x03E00008, 0, 0x03E00008, 0)                  # two functions' stubs: jr ra; nop
    names = b'sceTest\0'.ljust(16, b'\0') + b'mylib\0'.ljust(16, b'\0')
    numbers = words(0x11111111, 0x22222222)                      # the imported functions' numbers
    own = words(0xD632ACDB, 0xAAAA0001, 0x4, 0x8)                # exports: module_start at 4, one function at 8
    imports = struct.pack('<IHHBBHII', names_at, 0x11, 0x4000, 5, 0, 2, tables_at, stub_at)
    exports = struct.pack('<IHHBBHI', names_at + 16, 0, 0, 4, 0, 2, tables_at + 8)
    imports_at = tables_at + 24
    exports_at = imports_at + 20
    info_at = exports_at + 16
    info = struct.pack('<HH28s5I', 0, 0x101, b'tester', 0x1234, exports_at, exports_at + 16, imports_at, imports_at + 20)
    data = code + stubs + names + numbers + own + imports + exports + info
    kinds = [(0, 0, prx.R_HI16), (0, 4, prx.R_LO16), (0, 8, prx.R_26)]
    pointers = [imports_at, imports_at + 12, imports_at + 16, exports_at, exports_at + 12, tables_at + 16, tables_at + 20,
                info_at + 36, info_at + 40, info_at + 44, info_at + 48]
    entries = [(s, at, kind, 0, None) for s, at, kind in kinds] + [(0, at, prx.R_32, 0, None) for at in pointers]
    return made_up.build([(0, data, 7)], info_at=(0, info_at), relocs=made_up.table(entries), entry=4)


class Loading(unittest.TestCase):
    def test_module(self):
        m = prx.load(small_module(), BASE)
        self.assertEqual(m.problems, [])
        self.assertEqual((m.name, m.kernel, m.relocatable, m.start, m.entry, m.gp), ('tester', False, True, BASE, BASE + 4, 0x1234))
        self.assertEqual([(i.library, i.number, i.stub - BASE) for i in m.imports], [('sceTest', 0x11111111, 32), ('sceTest', 0x22222222, 40)])
        self.assertEqual([(e.library, e.number, e.address - BASE, e.is_variable) for e in m.exports],
                         [('mylib', 0xD632ACDB, 4, False), ('mylib', 0xAAAA0001, 8, False)])

    def test_a_program_that_does_not_start_at_0(self):
        # its own addresses all move by the same amount: segments, entry and what its relocations name
        code = words(1, 2, 3, 4, 5, 0x0C000404)                  # the last one jumps to its segment + 0x1010
        m = prx.load(made_up.build([(0x1000, code, 5)], relocs=made_up.table([(0, 20, prx.R_26, 0, None)]), entry=0x1010), BASE)
        self.assertEqual((m.start, m.entry, m.u32(m.entry)), (BASE + 0x1000, BASE + 0x1010, 5))

    def test_the_same_address_wherever_it_is_loaded(self):
        # the low half is signed, so the high half is one more for some bases and not for others
        for base in (0x08804000, 0x0880C000, 0x08900000, 0x08917100, 0x08917000):
            m = prx.load(small_module(), base)
            high, low = m.u32(base) & 0xFFFF, m.u32(base + 4) & 0xFFFF
            address = ((high << 16) + (low - 0x10000 if low & 0x8000 else low)) & 0xFFFFFFFF
            self.assertEqual(address, (base + 0x8F00 - 0x10000) & 0xFFFFFFFF, f'{base:08X}')
            self.assertEqual((m.u32(base + 8) & 0x03FFFFFF) << 2, base + 0x40)
            self.assertEqual(m.relocs[base + 8], prx.Reloc('26', 0, 0x40))
            self.assertEqual(m.relocs[base], prx.Reloc('hi', 0, 0x8F00 - 0x10000))

    def test_records_say_everything_generated_code_needs(self):
        """From a record and the segment's start alone, the same word comes out as in memory."""
        checked = 0
        for seed in range(0, 40):
            m = prx.load(made_up.random_program(seed), 0x08811000)
            for address, r in m.relocs.items():
                if address & 3 or any(a in m.relocs for a in (address - 3, address - 2, address - 1, address + 1, address + 2, address + 3)):
                    continue        # (broken entries that overlap a neighbour)
                target = (m.segments[r.segment].address + r.addend) & 0xFFFFFFFF
                word = m.u32(address)
                self.assertEqual(word, {'32': target, '26': word & 0xFC000000 | target >> 2 & 0x03FFFFFF,
                                        'hi': word & 0xFFFF0000 | (target + 0x8000) >> 16 & 0xFFFF,
                                        'lo': word & 0xFFFF0000 | target & 0xFFFF,
                                        '16': word & 0xFFFF0000 | target & 0xFFFF}[r.kind])
                checked += 1
        self.assertGreater(checked, 500)

    def test_same_image_as_ppsspp(self):
        """Random programs in both relocation formats, with a few broken entries: PPSSPP's loader
        (Core/ELF/ElfReader.cpp) made the recorded checksums."""
        with open(os.path.join(HERE, 'data', 'psp_golden.json'), encoding='utf-8') as f:
            golden = json.load(f)
        for seed, want in golden['programs'].items():
            m = prx.load(made_up.random_program(int(seed)), BASE)
            self.assertEqual(hashlib.sha256(m.image).hexdigest()[:16], want, f'program {seed}')
        for seed, want in golden['packed'].items():
            m = prx.load(made_up.clean_packed_program(int(seed), made_up.packed_short), BASE)
            self.assertEqual(hashlib.sha256(m.image).hexdigest()[:16], want, f'packed program {seed}')
        self.assertGreaterEqual(len(golden['programs']), 80)
        self.assertGreaterEqual(len(golden['packed']), 20)

    def test_packed_list_in_its_short_forms(self):
        for seed in range(12):
            plain = prx.load(made_up.clean_packed_program(seed, made_up.packed), BASE)
            short = prx.load(made_up.clean_packed_program(seed, made_up.packed_short), BASE)
            self.assertFalse([p for p in plain.problems + short.problems if 'relocation' in p])
            self.assertEqual(plain.image, short.image)
            self.assertEqual(plain.relocs, short.relocs)
            self.assertGreater(len(plain.relocs), 250)

    def test_packed_jumps(self):
        # 3 keeps what the word is, 6 always makes a j of it, 7 always a jal
        data = words(0x08000004, 0x0C000004, 0x0C000004, 0x08000004)
        entries = [(0, 0, 3, 0, None), (0, 4, 3, 0, None), (0, 8, 6, 0, None), (0, 12, 7, 0, None)]
        m = prx.load(made_up.build([(0, data, 5)], relocs2=made_up.packed_short(entries, 1)), BASE)
        to = BASE + 0x10 >> 2
        self.assertEqual([m.u32(BASE + 4 * i) for i in range(4)], [0x08000000 | to, 0x0C000000 | to, 0x08000000 | to, 0x0C000000 | to])

    def test_variables_and_flags(self):
        # an imported variable used in two places, an exported one, and a module of the system
        library, places, table = 0x34, 0x40, 0x4C
        info = struct.pack('<HH28s5I', 0x1000, 0x101, b'inner', 0, 0x54, 0x64, 0x64, 0x7C)
        data = (info + b'lib\0'.ljust(12, b'\0') + words(9 << 26 | 0x08900000 >> 2, 5 << 26 | 0x08900010 >> 2, 0) + words(places, 0x77) +
                struct.pack('<IHHBBHI', library, 0, 0, 4, 1, 1, 0x7C) +
                struct.pack('<IHHBBHIII', library, 0, 0, 6, 1, 0, 0, 0, table) + words(0x11, 0x22, 0x100, 0x200))
        self.assertEqual(len(data), 0x8C)
        m = prx.load(made_up.build([(0, data, 7)], info_at=(0, 0), kind=prx.ET_EXEC), 0)
        self.assertEqual((m.problems, m.kernel, m.name), ([], True, 'inner'))
        self.assertEqual(m.variable_imports, [('lib', 0x77, 0x08900000, 9), ('lib', 0x77, 0x08900010, 5)])
        self.assertEqual([(e.number, e.address, e.is_variable) for e in m.exports], [(0x11, 0x100, False), (0x22, 0x200, True)])

    def test_wrapper_with_version_details(self):
        self.assertEqual(prx.load(b'~SCE' + words(0x40) + bytes(0x38) + small_module(), BASE).name, 'tester')

    def test_table_of_a_part_that_is_not_loaded(self):
        # the same file twice: the table's section says which part it is for, and that part is loaded or it isn't
        data = made_up.build([(0, words(0x100, 0), 5)], relocs=made_up.table([(0, 0, prx.R_32, 0, None)]), with_sections=True)
        self.assertEqual(prx.load(data, BASE).u32(BASE), BASE + 0x100)
        sections, = struct.unpack_from('<I', data, 32)
        not_loaded = bytearray(data)
        struct.pack_into('<I', not_loaded, sections + 40 + 8, 0)        # the first real section's flags
        self.assertEqual(prx.load(bytes(not_loaded), BASE).u32(BASE), 0x100)

    def test_fixed_address_program(self):
        m = prx.load(made_up.build([(0x08900000, words(1, 2, 3, 4), 5)], entry=0x08900004, kind=prx.ET_EXEC), BASE)
        self.assertEqual((m.start, m.entry, m.relocatable, m.u32(0x08900008)), (0x08900000, 0x08900004, False, 3))


class RefusedFiles(unittest.TestCase):
    def message(self, data):
        with self.assertRaises(prx.ProgramError) as caught:
            prx.load(data)
        return caught.exception

    def test_encrypted(self):
        error = self.message(b'~PSP' + bytes(range(256)) * 4)
        self.assertIsInstance(error, prx.EncryptedProgram)
        self.assertIn('is encrypted', str(error))

    def test_plain_program_behind_that_header(self):
        self.assertEqual(prx.load(b'~PSP' + bytes(0x14C) + small_module(), BASE).name, 'tester')

    def test_others(self):
        self.assertIn('empty', str(self.message(bytes(4096))))
        self.assertIn('not a PSP program', str(self.message(b'MZ' + bytes(100))))
        self.assertIn('another processor', str(self.message(small_module()[:18] + b'\x03\0' + small_module()[20:])))
        self.assertIn('cut off', str(self.message(small_module()[:60])))
        self.assertIn('PBP', str(self.message(b'\0PBP' + bytes(100))))

    def test_small_files_that_ask_for_much(self):
        """The same bytes named again and again: refused or cut short, not gigabytes."""
        with self.assertRaises(prx.ProgramError):       # a hundred parts of 60 MB over each other
            prx.load(self.many_parts())
        for entry in (struct.pack('<IHHBBHIII', 0, 0, 0, 6, 200, 0, 0, 0, 0x100),       # variables that share a list of places
                      struct.pack('<IHHBBHII', 0, 0, 0, 5, 0, 200, 0x100, 0x100)):      # functions that share their numbers
            m = self.tables(imports=entry * 400)
            self.assertIn('longer import and export lists than the file can hold; the rest is ignored', m.problems)
            self.assertLess(len(m.imports) + len(m.variable_imports), 40000)
        m = self.tables(exports=struct.pack('<IHHBBHI', 0, 0, 0, 4, 0, 1000, 0x100) * 400)
        self.assertLess(len(m.exports), 40000)
        # relocation tables: every program header names the one table there is
        data = bytearray(made_up.build([(0, bytes(4096), 6)] , relocs=made_up.table([(0, 0, prx.R_32, 0, None)] * 100)))
        extra = bytes(data[52 + 32:52 + 64]) * 50
        offset = len(data)
        data += data[52:52 + 32] + extra
        struct.pack_into('<I', data, 28, offset)
        struct.pack_into('<H', data, 44, 51)
        self.assertIn('more relocations than the file can hold; the rest is ignored', prx.load(bytes(data), BASE).problems)

    @staticmethod
    def many_parts():
        header = bytearray(made_up.build([(0, words(1), 6)]))
        part = struct.pack('<8I', prx.PT_LOAD, 0, 0, 0, 0, 60 << 20, 6, 16)
        struct.pack_into('<I', header, 28, len(header))
        struct.pack_into('<H', header, 44, 100)
        return bytes(header) + part * 100

    @staticmethod
    def tables(imports=b'', exports=b''):
        """A program whose tables all use the same 16 KB behind 0x100: numbers that are never 0, then the end."""
        shared = 0x100
        body = b''.join(words(shared + 0x1000, 7) if i < 0x200 else words(1, 1) for i in range(0x800))
        at = shared + len(body) + 4
        info = struct.pack('<HH28s5I', 0, 0x101, b'greedy', 0, at, at + len(exports), at + len(exports), at + len(exports) + len(imports))
        data = info.ljust(shared, b'\0') + body + bytes(4) + exports + imports
        return prx.load(made_up.build([(0, data, 7)], info_at=(0, 0), kind=prx.ET_EXEC), 0)

    def test_damaged_files_never_crash(self):
        rng = random.Random(5)
        good = [small_module(), made_up.random_program(4), made_up.random_program(5), made_up.random_program(8)]
        for _ in range(1200):
            data = bytearray(rng.choice(good))
            for _ in range(rng.randrange(1, 6)):
                at = rng.randrange(4, len(data)) if rng.random() < 0.5 else rng.randrange(4, 180)
                data[at] = rng.choice((0, 0xFF, 0x80, rng.randrange(256)))
            if rng.random() < 0.2:
                data = data[:rng.randrange(len(data))]
            try:
                prx.load(bytes(data), BASE)
            except prx.ProgramError:
                pass


class Package(unittest.TestCase):
    def sfo(self):
        keys = b'DISC_ID\0LEVEL\0TITLE\0'
        values = b'TEST00001\0\0\0' + words(5) + 'Prüfung\0'.encode()
        rows = struct.pack('<HHIII', 0, 0x0204, 10, 12, 0) + struct.pack('<HHIII', 8, 0x0404, 4, 4, 12) + struct.pack('<HHIII', 14, 0x0204, 9, 9, 16)
        start = 20 + len(rows)
        return struct.pack('<4s4I', b'\0PSF', 0x101, start, start + len(keys), 3) + rows + keys + values

    def test_values_that_share_their_bytes(self):
        rows = b''.join(struct.pack('<HHIII', 0, 4, 8000, 8000, 0) for _ in range(500))
        start = 20 + len(rows)
        with self.assertRaises(pbp.PackageError):
            pbp.sfo(struct.pack('<4s4I', b'\0PSF', 0x101, start, start + 2, 500) + rows + b'A\0' + bytes(8000))

    def test_parts_and_title(self):
        title, program = self.sfo(), small_module()
        at = 40 + len(title)
        package = struct.pack('<4sI8I', b'\0PBP', 0x10000, 40, at, at, at, at, at, at, at + len(program)) + title + program
        parts = pbp.read(package)
        self.assertEqual(sorted(parts), ['DATA.PSP', 'PARAM.SFO'])
        self.assertEqual(pbp.sfo(parts['PARAM.SFO']), {'DISC_ID': 'TEST00001', 'LEVEL': 5, 'TITLE': 'Prüfung'})
        self.assertEqual(prx.load(parts['DATA.PSP'], BASE).name, 'tester')
        for size in range(len(package)):
            try:
                parts = pbp.read(package[:size])
                pbp.sfo(parts.get('PARAM.SFO', b''))
            except pbp.PackageError:
                pass


if __name__ == '__main__':
    unittest.main()
