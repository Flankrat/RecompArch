# SPDX-License-Identifier: GPL-3.0-or-later
"""The recompiler of the Master System, the Game Gear and the SG-1000: reading game files, cartridge boards, finding code through the banks,
and the library made of a game (tools/sms, tools/library_cores/core_sms.py). All programs are written here."""
import importlib.util
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(TOOLS))

# (other processors' tests have an asm.py and a make_tests.py too: in one run of all tests, this file must get its own ones, and leave
# none of them for the others)
_OURS = ("asm", "make_tests")
_others = {n: sys.modules.pop(n) for n in _OURS if n in sys.modules}
sys.path.insert(0, str(TOOLS / "sms_test"))
from asm import Asm  # noqa: E402
import make_tests  # noqa: E402
sys.path[:] = [p for p in sys.path if Path(p) != TOOLS / "sms_test"]
for _n in _OURS:
    del sys.modules[_n]
sys.modules.update(_others)
from sms import recompile  # noqa: E402
from sms.cart import BadFile, Cart  # noqa: E402
from sms.flow import find_code  # noqa: E402


def rom(first, *banks, size=0x4000):
    """A file of 16 KB pieces: `first` for address 0 on, then the others."""
    return b"".join(b + bytes([0x55]) * (size - len(b)) for b in (first, *banks))


def found(data):
    cart = Cart(data)
    return cart, find_code(cart, cart.entries())


class Files(unittest.TestCase):
    def test_what_is_no_game(self):
        for data in (b"", bytes(0x8000), b"\xFF" * 0x8000, b"\1" * 100, b"\1\2" * 0x200001, b"This is a text.\r\n" * 3000):
            with self.assertRaises(BadFile):
                Cart(data)

    def test_header_and_filling(self):
        plain = make_tests.game_gear()
        self.assertEqual(Cart(b"\xAA" * 512 + plain).bytes, plain)
        cart = Cart(make_tests.show()[:0xE000])
        self.assertEqual((cart.used, len(cart.bytes), cart.board), (0xE000, 0x10000, "sega"))

    def test_boards(self):
        self.assertEqual({k: Cart(v).board for k, v in make_tests.programs().items()}, {
            "show": "sega", "busy": "sega", "gear": "none", "sg": "none", "sg_plain": "none",
            "keeps8": "sega", "keeps16": "sega", "keeps32": "sega", "switched_off": "sega", "restless": "sega", "mixed": "none", "codemasters": "codemasters",
            "msx": "msx", "nemesis": "msx", "korean": "korean", "sega": "sega"})
        nemesis = Cart(make_tests.programs()["nemesis"])
        first = nemesis.entries()[0][1]
        self.assertEqual([nemesis.place(first, a) for a in (0, 0x2000, 0x4000, 0xC000)], [0xE000, 0x2000, 0, None])


class Flow(unittest.TestCase):
    def test_a_bank_chosen_with_a_number(self):
        a = Asm(0)
        a("LD A,n", 5)
        a("LD (nn),A", 0xFFFF)
        a("CALL nn", 0x8000)
        a("LD HL,nn", 0xFFFE)
        a("LD (HL),n", 3)
        a("CALL nn", 0x4000)
        a("RET")
        ret = b"\xC9"
        _, code = found(rom(a.bytes(), ret, ret, ret, ret, ret, ret, ret))
        self.assertIn((5 * 0x4000 - 0x8000, 0x8000), code.insns)
        self.assertIn((3 * 0x4000 - 0x4000, 0x4000), code.insns)
        self.assertNotIn((2 * 0x4000 - 0x8000, 0x8000), code.insns)
        self.assertEqual(code.chosen, {2: {5}, 1: {3}})

    def test_sdcc_calls_into_another_bank(self):
        a = Asm(0)
        a("LD E,n", 6)
        a("LD HL,nn", 0x8000)
        a("CALL nn", 0x100)
        a("RET")
        a.pad(0x100)
        a("JP (HL)")
        ret = b"\xC9"
        _, code = found(rom(a.bytes(), ret, ret, ret, ret, ret, ret, ret))
        self.assertIn((6 * 0x4000 - 0x8000, 0x8000), code.insns)
        self.assertEqual(code.computed, [(0, 0x100)])

    def test_tables(self):
        a = Asm(0)
        a("LD HL,nn", "table")
        a("ADD HL,DE")
        a("JP (HL)")
        a.label("table")
        for t in ("one", "two"):
            a("JP nn", t)
        a.label("one")
        a("INC A")
        a("RET")
        a.label("two")
        a("INC B")
        a("RET")
        _, code = found(rom(a.bytes(), b"\xC9"))
        for name in ("one", "two"):
            self.assertIn((0, a.labels[name]), code.leaders)
        self.assertEqual(code.computed, [])

    def test_straight_on_into_the_next_window(self):
        _, code = found(rom(b"\x04" + b"\x3C" * 0x3FFE + b"\x3E", b"\x05\xC9", b"\xC9", b"\xC9"))
        # (the instruction that lies in both isn't lost: both are the banks of the start)
        self.assertEqual(code.insns[0, 0x3FFF][0].text, "LD A,n")
        self.assertIn((0, 0x4001), code.insns)


class Library(unittest.TestCase):
    def test_as_the_hub_builds_it(self):
        spec = importlib.util.spec_from_file_location("core_sms", TOOLS / "library_cores" / "core_sms.py")
        core = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(core)
        game = make_tests.show()
        with tempfile.TemporaryDirectory() as d:
            files = core.CORE["recompile"](game, d + "/a", None)
            self.assertEqual([Path(f).name for f in files], ["game_000.c", "game_002.c", "game_003.c", "game_index.c"])
            index = Path(files[-1]).read_text()
            self.assertIn("SMS_LIBRARY_ABI, %d, 0x%08Xu," % (len(game), zlib.crc32(game)), index)
            self.assertNotIn("{0x2010u,", index)
            missed = Path(d, "missed.txt")
            missed.write_text("sms rom 2010 1\nsms ram 1 2 3 4\nsms rom zz 5\nnes rom 0 0\nsms rom 2010 9\nsms rom 9999999 1\n", encoding="utf-8")
            files = core.CORE["recompile"](game, d + "/b", str(missed))
            self.assertIn("{0x2010u, 0x2010u,", Path(files[-1]).read_text())
            with self.assertRaises(OSError):
                core.CORE["recompile"](bytes(0x4000), d + "/c", None)

    def test_every_file_is_listed(self):
        spec = importlib.util.spec_from_file_location("core_sms", TOOLS / "library_cores" / "core_sms.py")
        core = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(core)
        for f in core.CORE["files"]:
            self.assertTrue((TOOLS.parent / f).is_file(), f)


if __name__ == "__main__":
    unittest.main()
