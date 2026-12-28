# SPDX-License-Identifier: GPL-3.0-or-later
"""The TurboGrafx-16's recompiler: reading .pce files, the HuC6280's instructions, finding code through the memory map, and the
library made of a game (tools/pce, tools/huc6280, tools/library_cores/core_pce.py). All programs are written here."""
import importlib.util
import os
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent
ROOT = TOOLS.parent
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(TOOLS / "pce_test"))

from asm import Asm  # noqa: E402
from huc6280.flow import find_code  # noqa: E402
from huc6280.isa import TABLE, decode  # noqa: E402
from pce import recompile  # noqa: E402
from pce.card import BANK, TURN, BadFile, Card  # noqa: E402


def card(first, *banks, vectors=(0xE000,) * 5):
    """A card whose first bank is `first` (code for E000 on)."""
    bank0 = first + bytes([0xEA]) * (0x1FF6 - len(first)) + b"".join(v.to_bytes(2, "little") for v in vectors)
    return bank0 + b"".join(b + bytes([0xFF]) * (BANK - len(b)) for b in banks)


def assemble(org, *lines):
    a = Asm(org)
    for line in lines:
        a.label(line) if isinstance(line, str) else a(*line)
    return a.bytes()


START = (("SEI",), ("CSH",), ("CLD",))


class Cards(unittest.TestCase):
    def setUp(self):
        self.plain = card(assemble(0xE000, *START, "stay", ("BRA", "rel", "stay")), b"\x60")

    def test_header_and_turned_bits(self):
        for file in (self.plain, bytes(512) + self.plain, self.plain.translate(TURN), bytes(512) + self.plain.translate(TURN)):
            self.assertEqual(Card(file).bytes, self.plain)
            self.assertEqual(Card(file).crc, zlib.crc32(self.plain))

    def test_no_cards(self):
        for file in (b"", bytes(100), bytes(0x8000), b"\xFF" * 0x8000, b"\x07" * 20000, self.plain[:0x1FFF] + b"\x20" + self.plain[0x2000:]):
            with self.assertRaises(BadFile):
                Card(file)
        with self.assertRaises(BadFile):
            Card(self.plain * 700)

    def test_mirrors(self):
        def places(banks, asked):
            return [Card(self.plain[:BANK] + bytes(BANK * (banks - 1))).place(b) for b in asked]
        self.assertEqual(places(2, (0, 1, 2, 0x7F)), [0, BANK, 0, BANK])
        # 384 KB: 256 KB twice, then 128 KB four times. 512 KB: the upper half again. 768 KB: 512 KB, then 256 KB twice
        for banks, shown in ((0x30, [*range(0x20)] * 2 + [*range(0x20, 0x30)] * 4), (0x40, [*range(0x40), *range(0x20, 0x40)] + [*range(0x20, 0x40)]),
                             (0x60, [*range(0x40)] + [*range(0x40, 0x60)] * 2)):
            self.assertEqual(places(banks, range(0x80)), [b * BANK for b in shown], hex(banks))
        # 320 KB are filled up to 512 KB
        self.assertEqual(places(0x28, (0x27, 0x40, 0x5F)), [0x27 * BANK, 0x20 * BANK, 0x3F * BANK])
        self.assertEqual(places(0x80, (0x40, 0x7F)), [0x40 * BANK, 0x7F * BANK])
        self.assertIsNone(Card(self.plain).place(0xF8))


class Instructions(unittest.TestCase):
    def test_table(self):
        self.assertEqual(len(TABLE), 256)
        # by hand, from the public opcode table
        for op, text, length in ((0x00, "BRK #", 2), (0x02, "SXY", 1), (0x03, "ST0 #", 2), (0x0F, "BBR0 zprel", 3), (0x12, "ORA (zp)", 2), (0x1A, "INC a", 1),
                                 (0x20, "JSR abs", 3), (0x43, "TMA #", 2), (0x44, "BSR rel", 2), (0x53, "TAM #", 2), (0x54, "CSL", 1), (0x5A, "PHY", 1),
                                 (0x62, "CLA", 1), (0x64, "STZ zp", 2), (0x6C, "JMP (abs)", 3), (0x73, "TII block", 7), (0x7C, "JMP (absx)", 3), (0x80, "BRA rel", 2),
                                 (0x83, "TST #zp", 3), (0x89, "BIT #", 2), (0x93, "TST #abs", 4), (0x96, "STX zpy", 2), (0x9C, "STZ abs", 3), (0x9E, "STZ absx", 3),
                                 (0xA3, "TST #zpx", 3), (0xB3, "TST #absx", 4), (0xBE, "LDX absy", 3), (0xC3, "TDD block", 7), (0xD3, "TIN block", 7), (0xD4, "CSH", 1),
                                 (0xDA, "PHX", 1), (0xE3, "TIA block", 7), (0xF3, "TAI block", 7), (0xF4, "SET", 1), (0xF7, "SMB7 zp", 2), (0xFF, "BBS7 zprel", 3)):
            self.assertEqual((TABLE[op].text, TABLE[op].length), (text, length), hex(op))
        self.assertEqual([i.op for i in TABLE if not i.documented], [0x0B, 0x1B, 0x2B, 0x33, 0x3B, 0x4B, 0x5B, 0x5C, 0x63, 0x6B, 0x7B, 0x8B, 0x9B, 0xAB, 0xBB, 0xCB, 0xDB, 0xDC,
                                                                    0xE2, 0xEB, 0xFB, 0xFC])

    def test_cut_off(self):
        self.assertIsNone(decode(lambda a: 0x4C if a == 5 else None, 5))


class Finding(unittest.TestCase):
    def found(self, file, missed=""):
        c = Card(file)
        code = find_code(c, c.entries() + recompile.read_missed(missed, c))
        return code, {(a + s, a) for s, a in code.insns}

    def test_banks(self):
        """A bank mapped with a known number, the same bank elsewhere, and one nobody maps."""
        first = assemble(0xE000, *START, ("LDA", "#", 1), ("TAM", "#", 0x10), ("INC", "a"), ("TAM", "#", 0x20), ("JSR", "abs", 0x8000), ("JSR", "abs", 0xA000),
                         ("JSR", "abs", 0xC000), "stay", ("BRA", "rel", "stay"))
        code, places = self.found(card(first, b"\x1A\x60", b"\x3A\x60", b"\x60"))
        self.assertIn((BANK, 0x8000), places)
        self.assertIn((2 * BANK, 0xA000), places)
        self.assertFalse([p for p in places if p[0] >= 3 * BANK])
        self.assertEqual(len(code.unknown), 1)
        self.assertEqual(code.mapped, {4: {BANK}, 5: {2 * BANK}})
        # the list of a run names the one that was missed; lines that can't be aren't taken
        _, places = self.found(card(first, b"\x1A\x60", b"\x3A\x60", b"\x60"), "%d %d\n5 6 7\nx y\n%d %d\n" % (3 * BANK, 0xC000, 3 * BANK + 1, 0xC000))
        self.assertIn((3 * BANK, 0xC000), places)

    def test_cd(self):
        """A CD game's library has no code, and the file it was made from in its table."""
        with tempfile.TemporaryDirectory() as out:
            data = recompile.CD_MARK + bytes(2048)
            files, found = recompile.library(data, "game", out)
            with open(files[0], encoding="utf-8") as f:
                text = f.read()
        self.assertEqual(len(files), 1)
        self.assertIn("a CD game", found)
        self.assertIn("PCE_LIBRARY_ABI, %d, 0x%08Xu" % (len(data), zlib.crc32(data)), text)
        header = (Path(__file__).resolve().parents[2] / "runtime" / "retro_mesen" / "pce_console.h").read_text(encoding="utf-8")
        self.assertIn('kMark[] = "%s"' % recompile.CD_MARK[:-1].decode(), header)

    def test_own_ground(self):
        """Code that maps another bank over itself goes on in that one."""
        first = assemble(0xE000, *START, ("LDA", "#", 1), ("TAM", "#", 0x10), ("JMP", "abs", 0x8000))
        away = assemble(0x8000, ("LDA", "#", 2), ("TAM", "#", 0x10), ("BRK", "#", 0))
        _, places = self.found(card(first, away, b"\xEA\xEA\xEA\xEA\x1A\x60"))
        self.assertIn((2 * BANK + 4, 0x8004), places)
        self.assertNotIn((BANK + 4, 0x8004), places)

    def test_tables(self):
        first = assemble(0xE000, *START, ("JSR", "abs", "jump"), ("BRA", "rel", "stay"), "jump", ("JMP", "(absx)", "table"), "stay", ("BRA", "rel", "stay"), "table",
                         ("BBR0", "zprel", 0, 0xE040))  # (three bytes the next line writes over)
        at = first.index(b"\x0F")
        first = first[:at] + b"\x20\xE0\x24\xE0" + b"\0" * (0x20 - at - 4) + b"\x1A\x60\xEA\xEA\x3A\x60"
        code, places = self.found(card(first))
        self.assertTrue({(0x20, 0xE020), (0x24, 0xE024)} <= places)
        self.assertEqual((list(code.tables.values()), code.computed), ([2], []))

    def test_end_of_a_window(self):
        """An instruction that reaches into the next window isn't compiled: nobody knows what stands there."""
        first = assemble(0xE000, *START, ("LDA", "#", 1), ("TAM", "#", 0x10), ("JMP", "abs", 0x9FFE))
        _, places = self.found(card(first, b"\xEA" * 0x1FFE + b"\xEA\xAD"))
        self.assertIn((BANK + 0x1FFE, 0x9FFE), places)
        self.assertNotIn((BANK + 0x1FFF, 0x9FFF), places)


class Library(unittest.TestCase):
    def test_files(self):
        first = assemble(0xE000, *START, ("LDA", "#", 1), ("TAM", "#", 0x10), ("JSR", "abs", 0x8000), "stay", ("BRA", "rel", "stay"))
        game = bytes(512) + card(first, b"\x1A\x60", b"\x3A\x60")
        spec = importlib.util.spec_from_file_location("core_pce", TOOLS / "library_cores" / "core_pce.py")
        core = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(core)
        for name in core.CORE["files"]:
            self.assertTrue((ROOT / name).is_file(), name)
        with tempfile.TemporaryDirectory() as work:
            files = core.recompile(game, work, None)
            self.assertEqual([os.path.basename(f) for f in files], ["game_000.c", "game_001.c", "game_index.c"])
            index = Path(files[-1]).read_text(encoding="utf-8")
            self.assertIn("PCE_LIBRARY_ABI, %d, 0x%08Xu," % (len(game), zlib.crc32(game)), index)
            missed = Path(work) / "missed_code.txt"
            missed.write_text("pce rom 4000 5\npce ram 1 2 3 4\npce rom zz 5\nnes rom 0 0\npce rom 4000 9\n", encoding="utf-8")
            more = core.recompile(game, work, str(missed))
            self.assertIn("game_002.c", [os.path.basename(f) for f in more])
            with self.assertRaises(OSError):
                core.recompile(bytes(0x8000), work, None)


if __name__ == "__main__":
    unittest.main()
