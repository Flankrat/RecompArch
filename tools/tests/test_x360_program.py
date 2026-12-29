# SPDX-License-Identifier: GPL-3.0-or-later
"""Our own Xbox 360 test program (tools/x360_test): the assembler against tools/ppc.py, whose instruction table comes
from another source, and the made file: not encrypted, no key or signature in it, everything where its header says."""
import os
import struct
import sys
import unittest

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path[:0] = [TOOLS, os.path.join(TOOLS, 'x360_test')]
import make_program   # noqa: E402
import ppc            # noqa: E402
import ppc_asm        # noqa: E402

BASE = 0x82010000


def word(*call):
    a = ppc_asm.Asm(BASE)
    getattr(a, call[0])(*call[1:])
    return a.words


class Assembler(unittest.TestCase):
    # what each call must mean, by its fields as tools/ppc.py reads them
    CASES = [
        (('addi', 3, 4, -5), 'addi r3, r4, -0x5'), (('mulli', 12, 4, 5120), 'mulli r12, r4, 0x1400'),
        (('ori', 4, 5, 0xFFFF), 'ori r4, r5, 0xffff'), (('andi', 4, 5, 0xFF), 'andi. r4, r5, 0xff'),
        (('add', 3, 4, 5), 'add r3, r4, r5'), (('sub', 3, 4, 5), 'subf r3, r5, r4'), (('mullw', 3, 4, 5), 'mullw r3, r4, r5'),
        (('divwu', 3, 4, 5), 'divwu r3, r4, r5'), (('and_', 3, 4, 5), 'and r3, r4, r5'), (('andc', 3, 4, 5), 'andc r3, r4, r5'),
        (('or_', 3, 4, 5), 'or r3, r4, r5'), (('srw', 3, 4, 5), 'srw r3, r4, r5'), (('srawi', 3, 4, 9), 'srawi r3, r4, 9'),
        (('rlwinm', 3, 4, 2, 29, 29), 'rlwinm r3, r4, 2, 29, 29'),
        (('lwz', 3, -8, 1), 'lwz r3, -0x8(r1)'), (('lbz', 3, 1, 4), 'lbz r3, 0x1(r4)'), (('lhz', 3, 2, 4), 'lhz r3, 0x2(r4)'),
        (('lha', 3, 2, 4), 'lha r3, 0x2(r4)'), (('stw', 3, 4, 5), 'stw r3, 0x4(r5)'), (('stwu', 1, -240, 1), 'stwu r1, -0xf0(r1)'),
        (('stb', 3, 4, 5), 'stb r3, 0x4(r5)'), (('lwzx', 3, 4, 5), 'lwzx r3, r4, r5'), (('stwx', 3, 4, 5), 'stwx r3, r4, r5'),
        (('eieio',), 'eieio'), (('cmpw', 3, 4), 'cmp cr0, 0, r3, r4'), (('cmplw', 3, 4), 'cmpl cr0, 0, r3, r4'), (('cmpwi', 3, -1), 'cmpi cr0, 0, r3, -0x1'),
        (('blr',), 'bclr 20, 0'), (('bctr',), 'bcctr 20, 0'), (('mflr', 12), 'mfspr r12, 8'), (('mtlr', 12), 'mtspr 8, r12'), (('mtctr', 5), 'mtspr 9, r5'),
    ]

    def plain(self, text):
        """A line of disassembly without the ways of writing it that differ: spaces, cr0, hexadecimal"""
        text = text.lower().replace('cr0,', '').replace('(', ' ').replace(')', ' ').replace(',', ' ')
        out = []
        for part in text.split():
            try:
                out.append(str(int(part, 0)))
            except ValueError:
                out.append(part)
        return ' '.join(out)

    def test_against_ppc(self):
        for call, want in self.CASES:
            with self.subTest(call=call):
                words = word(*call)
                self.assertEqual(len(words), 1)
                self.assertEqual(self.plain(ppc.disasm(BASE, words[0])), self.plain(want))

    def test_8_bytes(self):
        # (instructions of the 64-bit processors, which the GameCube's, and so tools/ppc.py, doesn't have)
        self.assertEqual(word('ld', 31, -16, 1), [58 << 26 | 31 << 21 | 1 << 16 | 0xFFF0])
        self.assertEqual(word('std', 31, -16, 1), [62 << 26 | 31 << 21 | 1 << 16 | 0xFFF0])
        self.assertRaises(ValueError, word, 'std', 31, 2, 1)

    def test_numbers(self):
        def run(words):
            value = 0
            for w in words:
                op, imm = w >> 26, w & 0xFFFF
                if op == 24:
                    value |= imm
                else:
                    value = (imm ^ 0x8000) - 0x8000
                    value *= 0x10000 if op == 15 else 1
            return value & 0xFFFFFFFF
        for n in (0, 1, -1, 0x7FFF, 0x8000, -0x8000, -0x8001, 0xFFFF, 0x10000, 0x82028004, 0x7FC80714, 0xFFFFFFFF, 0x80000000, 0x80100000):
            with self.subTest(n=n):
                self.assertEqual(run(word('li', 3, n)), n & 0xFFFFFFFF)
                self.assertEqual((ppc_asm.high(n) * 0x10000 + ppc_asm.low(n)) & 0xFFFFFFFF, n & 0xFFFFFFFF)

    def test_branches(self):
        # (bc's two numbers: when it goes, and by which bit of the comparison: less, greater, equal)
        kinds = {'b': 'b', 'bl': 'bl', 'blt': 'bc 12 0', 'bgt': 'bc 12 1', 'beq': 'bc 12 2', 'bge': 'bc 4 0', 'ble': 'bc 4 1', 'bne': 'bc 4 2',
                 'bdnz': 'bc 16 0'}
        a = ppc_asm.Asm(BASE)
        a.label('back')
        a.eieio()
        for name in kinds:
            getattr(a, name)('back')
            getattr(a, name)('on')
        a.address(3, 'on')
        on = a.label('on')
        code = struct.unpack(f'>{len(a.words)}I', a.finish())
        self.assertEqual(on, 'on')
        end = a.labels['on']
        for n, want in enumerate(kinds.values()):
            for k, target in enumerate((BASE, end)):
                at = BASE + 4 * (1 + 2 * n + k)
                self.assertEqual(self.plain(ppc.disasm(at, code[(at - BASE) // 4])), f'{want} {target}')
        self.assertEqual((code[-2] & 0xFFFF) << 16 | code[-1] & 0xFFFF, end)

    def test_refuses(self):
        self.assertRaises(ValueError, word, 'addi', 3, 4, 0x8000)
        a = ppc_asm.Asm(BASE)
        a.b('nowhere')
        self.assertRaises(ValueError, a.finish)
        self.assertRaises(ValueError, ppc_asm.Asm(BASE).call, 'x', ('r', 12))   # (loading the arguments could change it)

    def test_a_function_gives_back_what_it_took(self):
        a = ppc_asm.Asm(BASE)
        with a.function('f', saves=3):
            a.bl('f')
        lines = [w for w in a.words]
        stores = {(w >> 21 & 31, w & 0xFFFF) for w in lines if w >> 26 == 62}
        loads = {(w >> 21 & 31, w & 0xFFFF) for w in lines if w >> 26 == 58}
        self.assertEqual(stores, loads)
        self.assertEqual({r for r, _ in stores}, {31, 30, 29})
        down = next(w for w in lines if w >> 26 == 37) & 0xFFFF
        up = [w for w in lines if w >> 16 == (14 << 10 | 1 << 5 | 1)][-1] & 0xFFFF
        self.assertEqual(0x10000 - down, up)
        self.assertEqual(up % 16, 0)
        self.assertEqual(a.functions, [('f', BASE, len(lines), 6)])


class File(unittest.TestCase):
    def setUp(self):
        self.file = make_program.make()
        self.size = self.u32(8)
        self.optional = dict(struct.unpack_from('>II', self.file, 0x18 + 8 * n) for n in range(self.u32(0x14)))
        self.image = self.file[self.size:].ljust(5 * make_program.PAGE, b'\0')

    def u32(self, at):
        return struct.unpack_from('>I', self.file, at)[0]

    def test_not_encrypted_and_nothing_secret(self):
        self.assertEqual(self.file[:4], b'XEX2')
        size, encryption, compression, there, zeros = struct.unpack_from('>IHHII', self.file, self.optional[0x3FF])
        self.assertEqual((size, encryption, compression), (16, 0, 1))
        self.assertEqual(self.size + there, len(self.file))
        self.assertEqual(there + zeros, 5 * make_program.PAGE)
        security = self.u32(0x10)
        info = self.file[security:security + 0x184]
        for name, start, length in (('signature', 8, 0x100), ('section digest', 0x114, 0x14), ('import digest', 0x12C, 0x14), ('medium', 0x140, 0x10),
                                    ('key', 0x150, 0x10), ('header digest', 0x164, 0x14)):
            with self.subTest(name):
                self.assertEqual(info[start:start + length], bytes(length))
        # the pages are the image's size
        pages = [self.u32(security + 0x184 + 0x18 * n) >> 4 for n in range(self.u32(security + 0x180))]
        self.assertEqual(sum(pages) * make_program.PAGE, self.u32(security + 4))
        self.assertEqual(self.u32(security + 4), 5 * make_program.PAGE)

    def test_title_is_the_recipes(self):
        import json
        with open(os.path.join(os.path.dirname(TOOLS), 'recipes', 'x360', 'owntest', 'recipe.json'), encoding='utf-8') as f:
            recipe = json.load(f)
        self.assertEqual(self.u32(self.optional[0x40006] + 0x0C), int(recipe['releases'][0]['title_id'], 16))

    def test_imports(self):
        at = self.optional[0x103FF]
        total, names, count = struct.unpack_from('>III', self.file, at)
        self.assertEqual(self.file[at + 12:at + 12 + names].replace(b'\0', b' ').split(), [b'xboxkrnl.exe', b'xam.xex'])
        seen, at = [], at + 12 + names
        for library in range(count):
            size, index, records = struct.unpack_from('>I32xHH', self.file, at)
            self.assertEqual((size, index), (0x28 + 4 * records, library))
            words = struct.unpack_from(f'>{records}I', self.file, at + 0x28)
            for value, thunk in zip(words[::2], words[1::2]):
                number, = struct.unpack_from('>I', self.image, value - make_program.IMAGE)
                first, second = struct.unpack_from('>II', self.image, thunk - make_program.IMAGE)
                self.assertEqual((first, second), (1 << 24 | number, 2 << 24 | number))
                seen.append((('xboxkrnl.exe', 'xam.xex')[library], number))
            at += size
        self.assertEqual(at, self.optional[0x103FF] + total)
        self.assertEqual(sorted(seen), sorted(make_program.IMPORTS.values()))

    def test_every_function_is_in_the_table(self):
        pe = struct.unpack_from('<I', self.image, 0x3C)[0]
        self.assertEqual(struct.unpack_from('<4sH', self.image, pe), (b'PE\0\0', 0x1F2))
        rva, size = struct.unpack_from('<II', self.image, pe + 24 + 96 + 8 * 3)
        end = make_program.CODE
        for n in range(size // 8):
            at, bits = struct.unpack_from('>II', self.image, rva + 8 * n)
            self.assertEqual(at, end)           # (one after the other, no gap)
            end = at + 4 * (bits >> 8 & 0x3FFFFF)
        self.assertEqual(struct.unpack_from('>I', self.image, end - make_program.IMAGE)[0] >> 24, 1)   # (then the calls into the system)
        self.assertTrue(make_program.CODE <= self.optional[0x10100] < end)

    def test_every_letter_is_drawn(self):
        import inspect
        import re
        texts = re.findall(r"d\.text\('([^']*)'\)", inspect.getsource(make_program.program_code))
        shown = {c for t in texts if t == t.upper() for c in t}
        self.assertIn('R', shown)
        self.assertLessEqual(shown - {' '}, set(make_program.LETTERS))

    def test_disc(self):
        image = make_program.disc(self.file)
        self.assertEqual(len(image) % 2048, 0)
        volume = image[32 * 2048:33 * 2048]
        self.assertEqual((volume[:20], volume[0x7EC:0x800]), (b'MICROSOFT*XBOX*MEDIA',) * 2)
        folder, size = struct.unpack_from('<II', volume, 20)
        left, right, start, length, kind, name = struct.unpack_from('<HHIIBB', image, folder * 2048)
        self.assertEqual((left, right, kind & 0x10, size), (0, 0, 0, 2048))
        self.assertEqual(image[folder * 2048 + 14:folder * 2048 + 14 + name], b'default.xex')
        self.assertEqual(image[start * 2048:start * 2048 + length], self.file)

    def test_same_file_each_time_and_auto_differs_in_one_word(self):
        self.assertEqual(self.file, make_program.make())
        auto = make_program.make(auto=True)
        self.assertEqual([n for n in range(len(auto)) if auto[n] != self.file[n]], [self.size + make_program.DATA - make_program.IMAGE + 3])


if __name__ == '__main__':
    unittest.main()
