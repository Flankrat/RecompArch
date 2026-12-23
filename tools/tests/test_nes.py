# SPDX-License-Identifier: GPL-3.0-or-later
"""NES cartridges (tools/nes): reading .nes files, and following code through switched banks.

The program's own reader (runtime/nes) is compared with this one by recomparch_nes_test. All
files here are made up."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from m6502 import emit_blocks, flow  # noqa: E402
from nes import nes_file, recompile  # noqa: E402
from nes.cartridge import Cartridge  # noqa: E402


def file(prg, mapper=0, header=None):
    head = header or bytes([len(prg) // 0x4000, 0, (mapper & 15) << 4, mapper & 0xF0]) + bytes(8)
    return b"NES\x1a" + head + prg


def program(size, **pieces):
    """A program full of RTS; pieces: x<place> = bytes"""
    prg = bytearray([0x60]) * size
    for name, data in pieces.items():
        at = int(name[1:], 16)
        prg[at:at + len(data)] = bytes(data)
    return bytes(prg)


class File(unittest.TestCase):
    def refused(self, data, result):
        with self.assertRaises(nes_file.BadFile) as e:
            nes_file.read(data)
        self.assertEqual(e.exception.result, result)
        self.assertEqual(str(e.exception), nes_file.MESSAGES[result])

    def test_an_ordinary_file(self):
        prg = program(0x8000, x10=[1])
        f = nes_file.read(b"NES\x1a" + bytes([2, 1, 0x43, 0x10]) + bytes(8) + prg + bytes(range(256)) * 32)
        self.assertEqual((f.version, f.mapper, f.prg, len(f.chr), f.mirroring, f.battery), (1, 0x14, prg, 0x2000, 1, 1))
        self.assertEqual((f.prg_ram, f.prg_save_ram, f.chr_ram), (0, 0x2000, 0))

    def test_a_trainer_lies_before_the_program(self):
        prg = program(0x4000, x0=[1])
        f = nes_file.read(b"NES\x1a" + bytes([1, 0, 4, 0]) + bytes(8) + bytes(range(256)) * 2 + prg)
        self.assertEqual((f.trainer, f.prg, f.chr_ram), (bytes(range(256)) * 2, prg, 0x2000))

    def test_nes_2(self):
        prg = program(0x6000, x0=[1])
        head = bytes([13 << 2 | 1, 0, 0x52, 0xA8, 0x73, 0x0F, 0x79, 0x07, 1, 0, 0, 42])
        f = nes_file.read(b"NES\x1a" + head + prg)
        self.assertEqual((f.version, f.mapper, f.submapper, f.prg), (2, 0x3A5, 7, prg))
        self.assertEqual((f.prg_ram, f.prg_save_ram, f.chr_ram, f.chr_save_ram, f.timing, f.expansion), (64 << 9, 64 << 7, 64 << 7, 0, 1, 42))

    def test_a_tools_name_in_the_header_is_no_mapper_number(self):
        f = nes_file.read(b"NES\x1a\x01\x00\x10DiskDude!" + program(0x4000, x0=[1]))
        self.assertEqual((f.version, f.mapper), (0, 1))

    def test_damaged_files(self):
        good = file(program(0x4000, x0=[1]))
        self.refused(good[:-1], nes_file.CUT_OFF)
        self.refused(good[:16], nes_file.CUT_OFF)
        self.refused(good + bytes(0x2000), nes_file.TOO_LONG)
        self.assertEqual(nes_file.read(good + bytes(0x1FFF)).extra, 0x1FFF)
        self.refused(good[:15], nes_file.NOT_NES)
        self.refused(b"", nes_file.NOT_NES)
        self.refused(good[1:], nes_file.NOT_NES)
        self.refused(good[:4] + b"\0" + good[5:], nes_file.NO_PROGRAM)
        self.refused(file(bytes(0x4000)), nes_file.EMPTY)
        self.refused(file(b"\xff" * 0x4000), nes_file.EMPTY)
        self.refused(b"NES\x1a" + bytes([255, 0, 0, 8, 0, 15]) + bytes(100), nes_file.TOO_LARGE)
        self.refused(b"FDS\x1a" + bytes(70000), nes_file.OTHER_FORMAT)


class Banks(unittest.TestCase):
    VECTORS = [0x00, 0xC0, 0x00, 0xC0, 0x00, 0xC0]

    def find(self, prg, mapper):
        cart = Cartridge(nes_file.read(file(prg, mapper)))
        return cart, flow.find_code(cart, cart.entries())

    def test_16_kb_shown_twice(self):
        # jsr 8010: the same place, seen at another address, is other code
        cart, code = self.find(program(0x4000, x0=[0x20, 0x10, 0x80, 0x20, 0x10, 0xC0, 0x60], x3FFA=self.VECTORS), 0)
        self.assertIn((-0xC000, 0xC000), code.insns)
        self.assertIn((-0x8000, 0x8010), code.insns)
        self.assertIn((-0xC000, 0xC010), code.insns)

    def test_a_bank_chosen_with_a_fixed_number(self):
        # lda #2  sta C100  jsr 8020: board 2 now shows its third bank there
        pieces = {"x1C000": [0xA9, 0x02, 0x8D, 0x00, 0xC1, 0x20, 0x20, 0x80, 0x60], "x1FFFA": self.VECTORS, "x8020": [0xE8, 0x60]}
        cart, code = self.find(program(0x20000, **pieces), 2)
        self.assertIn((0x8000 - 0x8000, 0x8021), code.insns)
        self.assertEqual(code.unknown, set())

    def test_a_bank_nobody_knows(self):
        # stx C100  jsr 8020
        pieces = {"x1C000": [0x8E, 0x00, 0xC1, 0x20, 0x20, 0x80, 0xE8, 0x60], "x1FFFA": self.VECTORS}
        cart, code = self.find(program(0x20000, **pieces), 2)
        self.assertEqual(code.unknown, {(0x1C000 - 0xC000, 0xC003)})
        self.assertIn((0x1C000 - 0xC000, 0xC006), code.insns)  # goes on behind the call

    def test_a_jump_inside_a_switched_bank_stays_in_it(self):
        cart = Cartridge(nes_file.read(file(program(0x20000, x4100=[0x4C, 0x00, 0x91]), 2)))
        code = flow.find_code(cart, [(0x4000 - 0x8000, 0x8100)])
        self.assertEqual(sorted(code.insns), [(-0x4000, 0x8100), (-0x4000, 0x9100)])

    def test_every_32_kb_bank_has_its_own_vectors(self):
        pieces = {"x7FFA": [0x00, 0x90] * 3, "xFFFA": [0x00, 0xA0] * 3}
        cart, code = self.find(program(0x10000, **pieces), 7)
        self.assertEqual(sorted(code.leaders), [(-0x8000, 0x9000), (0, 0xA000)])

    def test_mmc3_starts_in_its_last_bank_and_knows_the_one_before(self):
        cart = Cartridge(nes_file.read(file(program(0x20000, x1FFFA=[0x00, 0xE0, 0x00, 0xE0, 0x00, 0xC0]), 4)))
        self.assertEqual(set(cart.entries()), {(0x1E000 - 0xE000, 0xE000), (0x1C000 - 0xC000, 0xC000)})

    def test_an_instruction_over_the_end_of_a_bank_is_left_alone(self):
        cart = Cartridge(nes_file.read(file(program(0x20000, x3FFE=[0xEA, 0x4C]), 2)))
        code = flow.find_code(cart, [(-0x8000, 0xBFFE)])
        self.assertEqual(sorted(code.insns), [(-0x8000, 0xBFFE)])

    def test_functions_end_where_banks_end(self):
        # MMC3's windows are 8 KB: code that runs from one bank into the next one of the file
        cart = Cartridge(nes_file.read(file(program(0x20000, x1DFFE=[0xEA] * 4), 4)))
        text, code = emit_blocks.emit_code(cart, [(0x1C000 - 0xC000, 0xDFFE), (0x1E000 - 0xE000, 0xE000)], "t", 400, cart.bank)
        self.assertEqual(text.count("static void t_"), 2)

    def test_sizes_no_board_has(self):
        prg = program(0x1800, x0=[1])
        cart = Cartridge(nes_file.read(b"NES\x1a" + bytes([11 << 2 | 1, 0, 0, 8, 0, 15]) + bytes(6) + prg))
        self.assertEqual((cart.windows, cart.entries()), ([], []))


class Recompile(unittest.TestCase):
    PIECES = {"x1C000": [0x4C, 0x00, 0xC0], "x1FFFA": [0x00, 0xC0] * 3, "x8020": [0xE8, 0x60]}

    def test_missed_code_is_found_the_next_time(self):
        data = file(program(0x20000, **self.PIECES), 2)
        text, code, _ = recompile.recompile(data)
        self.assertNotIn((0, 0x8020), code.insns)
        self.assertIn("game_blocks[]", text)
        _, code, _ = recompile.recompile(data, "32800 32800\n")
        self.assertIn((0, 0x8021), code.insns)

    def test_a_list_that_is_damaged_or_of_another_game(self):
        cart = Cartridge(nes_file.read(file(program(0x20000, **self.PIECES), 2)))
        good = "%d %d" % (0x8020, 0x8020)
        for bad in ("", "x y", "1", "1 2 3", "-5 32800", "99999999 32800", "32800 100", "32800 70000", "32801 32800", "\u0661 32800"):
            self.assertEqual(recompile.read_missed(bad + "\n" + good, cart), [(0, 0x8020)])

    def test_nothing_to_recompile(self):
        text, code, _ = recompile.recompile(file(program(0x4000, x0=[1], x3FFA=[0, 3] * 3)))
        self.assertEqual(code.insns, {})
        self.assertIn("nullptr", text)


if __name__ == "__main__":
    unittest.main()
