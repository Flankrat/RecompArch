# SPDX-License-Identifier: GPL-3.0-or-later
"""PlayStation 3: the decoder, the translator (tools/ps3/ppu_translate.py) and the survey tool.

The small programs in here are put together from instruction words by hand. The last class translates and
interprets whole C programs (tools/ps3_test/programs) and compares what they print with QEMU's PowerPC;
it needs a compiler for 64-bit PowerPC and QEMU (Debian, Ubuntu: gcc-powerpc64-linux-gnu, qemu-user) and
is skipped without them."""
import math
import os
import pathlib
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import unittest.mock

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "ps3"))
sys.path.insert(0, str(ROOT / "tools" / "tests"))
import build_game  # noqa: E402
import cxx_compiler  # noqa: E402
import ppu_isa  # noqa: E402
import ppu_translate  # noqa: E402
import ps3_program  # noqa: E402
import survey  # noqa: E402

CODE, DATA = 0x10000, 0x20000
BLR, NOP, BCTR = 0x4E800020, 0x60000000, 0x4E800420


def b(here, to, link=0):
    return 0x48000000 | (to - here) & 0x3FFFFFC | link


def make_elf(code, data=b"", kind=2, headers=(), physical=0, data_at=DATA):
    """Code at CODE, data at DATA (or further on); the first two words of the data are the start descriptor."""
    text = struct.pack(f">{len(code)}I", *code)
    place = max(0x3000, 0x1000 + len(text))  # of the data in the file
    segments = [(1, 5, 0x1000, CODE, physical, len(text), len(text)), (1, 6, place, data_at, 0, len(data), len(data) + 64), *headers]
    f = bytearray(place + len(data))
    f[:64] = struct.pack(">4sBBBB8xHHIQQQIHHHHHH", b"\x7fELF", 2, 2, 1, 0, kind, 21, 1, data_at if kind == 2 else 0, 64, 0, 0, 64, 56,
                         len(segments), 0, 0, 0)
    for k, (t, flags, offset, address, paddr, filesz, memsz) in enumerate(segments):
        struct.pack_into(">IIQQQQQQ", f, 64 + 56 * k, t, flags, offset, address, paddr, filesz, memsz, 4)
    f[0x1000:0x1000 + len(text)] = text
    f[place:] = data
    return bytes(f)


def find(code, data, **more):
    return ppu_translate.Finder(ps3_program.read_program(make_elf(code, data, **more))).find()


START = struct.pack(">2I", CODE, DATA + 0x100)  # the start descriptor


class DecoderTest(unittest.TestCase):
    def test_every_entry_is_recognised_and_only_once(self):
        names = set()
        for primary, entries in ppu_isa._TABLE.items():
            for mask, value, name, _ in entries:
                self.assertNotIn(name, names)
                names.add(name)
                for low in range(2048):
                    if low & mask == value:
                        self.assertEqual(ppu_isa.decode(primary << 26 | low), name)
        self.assertEqual(len(names), 377)

    def test_not_an_instruction(self):
        for word in (0, 0x00000001, 0x10000030, 31 << 26 | 1023 << 1):
            self.assertIsNone(ppu_isa.decode(word))

    def test_branches(self):
        self.assertEqual(ppu_isa.branch_target(0x4BFFFFFC, 0x10010), 0x1000C)
        self.assertEqual(ppu_isa.branch_target(0x4182FFF0, 0x10010), 0x10000)
        self.assertEqual(ppu_isa.branch_target(0x48000102, 0x10010), 0x100)


class FinderTest(unittest.TestCase):
    def test_calls_shared_ends_and_gaps(self):
        code = [b(CODE, CODE + 16, 1), 0x41820008, NOP, BLR,  # start: calls the next, "beq" over a nop
                0x38600001, b(CODE + 20, CODE + 12),          # goes on in the middle of the first
                NOP, 0,                                       # filling
                0x38600002, BLR]                              # nobody names this one
        f = find(code, START)
        self.assertEqual(sorted(f.functions), [CODE, CODE + 16, CODE + 32])
        self.assertIn(CODE + 12, f.functions[CODE + 16])  # the shared end is written out twice
        self.assertIn(CODE + 12, f.functions[CODE])
        self.assertEqual(ppu_translate.summary(f)["from_gaps"], 1)

    def test_start_in_the_middle_of_another(self):
        code = [NOP, NOP, 0x38600001, BLR, b(CODE + 16, CODE + 8, 1), BLR]
        data = START + struct.pack(">2I", CODE + 16, DATA + 0x100)
        f = find(code, data)
        self.assertEqual(sorted(f.functions[CODE]), [CODE, CODE + 4])  # and then a jump to the function at +8
        with tempfile.TemporaryDirectory() as t:
            ppu_translate.translate(f.p, pathlib.Path(t))
            text = (pathlib.Path(t) / "ppu_code_0.cpp").read_text()
        self.assertIn(f"PPU_TAIL ppu_{CODE + 8:08X}(c);", text)

    def test_much_shared_code(self):
        # 300 functions that jump to places of their own in one stretch of 6,000 instructions: written out for each it
        # would be 150 times the program
        n, length = 300, 6000
        code = [b(CODE + 4 * k, CODE + 4 * n + 80 * k) for k in range(n)] + [0x38630001] * length + [BLR]
        data = b"".join(struct.pack(">2I", CODE + 4 * k, DATA + 0x100) for k in range(n))
        f = find(code, data)
        self.assertLess(sum(map(len, f.functions.values())), 50000)  # (900,000 without the limit)
        self.assertEqual({at for c in f.functions.values() for at in c}, {CODE + 4 * k for k in range(len(code))})
        self.assertTrue(all(start in c for start, c in f.functions.items()))

    def test_long_chain_of_calls(self):
        # each calls the next and a place inside one long function, which was gone through again for every one of them
        n, length = 2000, 20000
        long_one = CODE + 12 * n + 4
        code = [w for k in range(n) for w in (b(CODE + 12 * k, CODE + 12 * k + 12, 1), b(CODE + 12 * k + 4, long_one + 40 * (n - k), 1), BLR)]
        code += [BLR] + [0x38630001] * length + [BLR]
        started = time.process_time()
        f = find(code, START + struct.pack(">2I", long_one, DATA + 0x100), data_at=CODE + 0x100000)
        self.assertEqual(len(f.functions), 2 * n + 2)
        self.assertLess(time.process_time() - started, 5)  # (0.2 s; 11 s before)

    def test_numbers_among_the_code(self):
        # Constants look like instructions: 1.0 is an addis, 3.14 a bc. Followed anew from each of them, a table of 16 KB
        # took 5.6 seconds and one of 256 KB would have taken 24 minutes.
        n = 32768
        sines = [struct.unpack(">I", struct.pack(">f", math.sin(2 * math.pi * (k + 0.5) / n)))[0] for k in range(n)]
        same = [0x38630001] * n
        # each half of these runs into a jump, and that leads to something that is no instruction
        jumps = [w for k in range(n // 64) for w in [0x38630001] * 63 + [b(256 * k + 252, 256 * n // 64)]]
        for table in (sines, same, jumps):
            started = time.process_time()
            f = find([BLR, 0] + table + [0, 0, 0x38600002, BLR], START, data_at=CODE + 0x100000)
            self.assertLess(time.process_time() - started, 4)  # (0.2 s)
            self.assertEqual(sorted(f.functions), [CODE, CODE + 4 * (n + 4)])  # nothing of the table, but what stands behind it
        # 2,000 lone jumps into one stretch of code: it is gone through once, not for each
        code = [BLR, 0] + [b(4 * k, 4 * (2000 + 8 * k)) for k in range(2000)] + [0x38630001] * 20000 + [BLR]
        started = time.process_time()
        f = ppu_translate.Finder(ps3_program.read_program(make_elf(code, START, data_at=CODE + 0x100000)))
        self.assertTrue(f._gaps({CODE}))
        self.assertLess(time.process_time() - started, 2)  # (0.1 s; 6 s if every jump is followed to the end)

    def test_guesses_against_a_plain_search(self):
        # What is remembered between guesses may save time, but never change what is found: the plain way follows the
        # code anew from every word
        class Plain(ppu_translate.Finder):
            def _gaps(self, starts):
                known, fresh = {at for code in self.functions.values() for at in code}, False
                for at in (a for first, end in self.p.code for a in range(first, end, 4)):
                    if at in known or at in self.guessed or self.word(at) in (0, NOP):
                        continue
                    self.guessed.add(at)
                    code, _ = self.explore(at, starts)
                    if None not in code.values() and len(code) > 1:
                        starts.add(at)
                        self.tocs.setdefault(at, self.usual_toc)
                        known.update(code)
                        fresh = True
                return fresh

        r = random.Random(1)
        from_gaps = 0
        for number in range(600):
            n = r.choice((6, 20, 60))
            code = []
            for k in range(n):
                to = 4 * (r.randrange(n) - k)
                code.append(r.choices((0x38630001, 0x48000000 | to & 0x3FFFFFC, 0x41820000 | to & 0xFFFC, BLR, 0x4D820020, 0, NOP, 1, 0x3F800000, 0x40490FDB, BCTR),
                                      (35, 18, 18, 8, 3, 3, 2, 5, 4, 3, 1))[0])
            starts = b"".join(struct.pack(">2I", CODE + 4 * r.randrange(n), DATA + 0x100) for _ in range(r.choice((1, 3))))
            program = ps3_program.read_program(make_elf(code, starts))
            with unittest.mock.patch.object(ppu_translate, "MOST_COPIES", r.choice((4, 1, 0))):
                plain, ours = Plain(program).find(), ppu_translate.Finder(program).find()
            self.assertEqual((ours.functions, ours.unresolved, ours.guessed & set(ours.functions)), (plain.functions, plain.unresolved, plain.guessed & set(plain.functions)), number)
            self.assertEqual(ours.kept, sum(map(len, ours.functions.values())))
            from_gaps += len(ours.guessed & set(ours.functions))
        self.assertGreater(from_gaps, 1000)

    def test_unshared_code_stays_whole(self):
        # also when there are too many copies already: a branch inside a function is no reason to cut it
        code = [0x41820008, NOP, BLR] * 3
        with unittest.mock.patch.object(ppu_translate, "MOST_COPIES", 0):
            f = find(code, b"".join(struct.pack(">2I", CODE + 12 * k, DATA + 0x100) for k in range(3)))
        self.assertEqual({s: len(c) for s, c in f.functions.items()}, {CODE + 12 * k: 3 for k in range(3)})
        # and what is cut off becomes a function of its own
        code = [b(CODE + 4 * k, CODE + 12) for k in range(3)] + [NOP, BLR]
        with unittest.mock.patch.object(ppu_translate, "MOST_COPIES", 0):
            f = find(code, b"".join(struct.pack(">2I", CODE + 4 * k, DATA + 0x100) for k in range(3)))
        self.assertIn(CODE + 12, f.functions)

    def test_what_may_follow(self):
        self.assertEqual(sorted(find([0x4D820020, BLR], START).functions[CODE]), [CODE, CODE + 4])  # beqlr
        self.assertEqual(sorted(find([0x429F0005, BLR], START).functions), [CODE])  # "call" of the next one: asks for its own address

    def test_guesses_that_meet(self):
        # What an earlier guess has seen counts for a later one: +8 and +16 both go to the good end at +32, +24 to the bad one at +40
        code = [BLR, 0, 0x38600001, b(CODE + 12, CODE + 32), 0x38600002, b(CODE + 20, CODE + 32), 0x38600003, b(CODE + 28, CODE + 40),
                0x38600004, BLR, 0x38600005, 1]
        f = find(code, START)
        self.assertEqual({s: sorted(c) for s, c in f.functions.items()},
                         {CODE: [CODE], CODE + 8: [CODE + 8, CODE + 12, CODE + 32, CODE + 36], CODE + 16: [CODE + 16, CODE + 20, CODE + 32, CODE + 36]})

    def test_goes_on_over_a_gap(self):
        # +8 belongs to a function of its own, in the middle of the first, which goes on there and behind it
        code = [0x4182000C, NOP, BLR, 0x38600001, BLR]
        f = find(code, START + struct.pack(">2I", CODE + 8, DATA + 0x100))
        self.assertEqual(sorted(f.functions[CODE]), [CODE, CODE + 4, CODE + 12, CODE + 16])
        lines = self.written(f)
        k = next(k for k, line in enumerate(lines) if "op_ori" in line)
        self.assertEqual(lines[k + 1].strip(), f"PPU_TAIL ppu_{CODE + 8:08X}(c);")

    def test_trap_that_may_strike(self):
        f = find([0x0C830005, BLR], START)  # tweqi r3,5
        self.assertEqual(sorted(f.functions[CODE]), [CODE, CODE + 4])
        f = find([0x7FE00008, BLR], START)  # always
        self.assertEqual(sorted(f.functions[CODE]), [CODE])

    def test_call_that_may_not_happen(self):
        text = "\n".join(self.written(find([0x40820009, BLR, BLR], START)))  # bnel
        self.assertRegex(text, rf"BranchTaken.*PPU_CALL\(ppu_{CODE + 8:08X}\(c\), 0x{CODE + 4:08X}u\)( \}})? else c\.lr = 0x{CODE + 4:08X}u;")

    def written(self, f):
        with tempfile.TemporaryDirectory() as t:
            ppu_translate.translate(f.p, pathlib.Path(t))
            lines = (pathlib.Path(t) / "ppu_code_0.cpp").read_text().splitlines()
            return [line for line in lines if "c.budget -=" not in line]  # (counting time is another matter)

    def jump_table(self, check=0x28030002, entries=(0x20, 0x28, 0x30)):
        code = [check, 0x4181001C,                    # cmplwi r3,2 ; bgt to the end
                0x81220008, 0x78631764,               # lwz r9,8(r2) ; sldi r3,r3,2
                0x7C6918AE + (341 * 2 - 0xAE), 0x7C634A14, 0x7C6903A6, BCTR,  # lwax r3,r9,r3 ; add r3,r3,r9 ; mtctr r3 ; bctr
                BLR, NOP, 0x38600001, BLR, 0x38600002, BLR]
        table = DATA + 0x40
        data = bytearray(0x140)
        data[:8] = START
        struct.pack_into(">I", data, 0x108, table)
        for k, e in enumerate(entries):
            struct.pack_into(">i", data, 0x40 + 4 * k, CODE + e - table)
        return find(code, bytes(data)), code

    def test_jump_table(self):
        f, code = self.jump_table()
        self.assertEqual(ppu_isa.decode(code[4]), "lwax")
        self.assertEqual(f.tables, {CODE + 28: [CODE + 0x20, CODE + 0x28, CODE + 0x30]})
        self.assertFalse(f.unresolved)

    def test_jump_table_ends_where_it_stops_making_sense(self):
        f, _ = self.jump_table(entries=(0x20, 0x28, 0x7000))
        self.assertEqual(f.tables, {CODE + 28: [CODE + 0x20, CODE + 0x28]})

    def test_unknown_jump_stays_a_jump(self):
        f = find([0x7C6903A6, BCTR], START)  # to an address from outside
        self.assertEqual(f.unresolved, {CODE + 4})
        with tempfile.TemporaryDirectory() as t:
            ppu_translate.translate(f.p, pathlib.Path(t))
            self.assertIn("const uint32_t to = uint32_t(c.ctr) & ~3u; if (to <= 0x00010004u) PPU_STOP_POINT PPU_JUMP(to)", (pathlib.Path(t) / "ppu_code_0.cpp").read_text())


class ReaderTest(unittest.TestCase):
    def test_refused(self):
        good = make_elf([BLR], START)
        for data, word in ((b"SCE\0" + bytes(100), "protected"), (b"hello", "not a PlayStation 3"), (good[:18] + b"\0\x3e" + good[20:], "another kind"),
                           (good[:0x3000], "damaged"), (make_elf([BLR], struct.pack(">2I", 0x99000, 0)), "damaged")):
            with self.assertRaisesRegex(ps3_program.NotReadable, word):
                ps3_program.read_program(data)

    def test_code_section_beyond_the_file(self):
        elf = bytearray(make_elf([NOP, BLR], START))
        sections = b"".join(struct.pack(">IIQQQQ24x", 0, 1, 6, CODE, 0x1000, size) for size in (0x8000000, 8, 8))
        struct.pack_into(">Q", elf, 40, len(elf))
        struct.pack_into(">HH", elf, 58, 64, 3)
        p = ps3_program.read_program(bytes(elf) + sections)
        self.assertEqual(p.code, [(CODE, CODE + 8)])  # the impossible one left out, the same one twice counted once

    def test_code_section_at_an_odd_place(self):
        elf = bytearray(make_elf([NOP, BLR], START))
        struct.pack_into(">Q", elf, 40, len(elf))
        struct.pack_into(">HH", elf, 58, 64, 1)
        p = ps3_program.read_program(bytes(elf) + struct.pack(">IIQQQQ24x", 0, 1, 6, CODE + 2, 0x1002, 4))
        self.assertEqual(p.code, [(CODE, CODE + 8)])  # left out: the segment counts

    def test_damaged_parts(self):
        elf = bytearray(make_elf([NOP, BLR], START))
        struct.pack_into(">Q", elf, 64 + 40, 4)  # smaller in memory than in the file
        with self.assertRaisesRegex(ps3_program.NotReadable, "damaged"):
            ps3_program.read_program(bytes(elf))
        for kind in (2, 0xFFA4):  # a program and a module without any parts
            elf = bytearray(make_elf([NOP, BLR], START, kind=kind))
            struct.pack_into(">H", elf, 56, 0)
            with self.assertRaisesRegex(ps3_program.NotReadable, "damaged"):
                survey.survey(bytes(elf), {})

    def test_64_bit_descriptor(self):
        p = ps3_program.read_program(make_elf([NOP, BLR], struct.pack(">3Q", CODE + 4, DATA + 0x100, 0) + bytes(256)))
        self.assertEqual((p.entry, p.toc), (CODE + 4, DATA + 0x100))

    def test_homebrew_layout(self):
        # as PSL1GHT links it: a start descriptor whose second word is no register 2, then descriptors of two
        # 64-bit numbers, zero, and both again in 32 bits; register 2 points to behind the data
        toc, functions = DATA + 0x8100, [CODE, CODE + 8, CODE + 16]
        data = struct.pack(">2I4x4x", CODE, CODE) + b"".join(struct.pack(">3Q", a, toc, a << 32 | toc) for a in functions)
        p = ps3_program.read_program(make_elf([NOP, BLR] * 3, data))
        self.assertEqual((p.entry, p.toc, p.functions), (CODE, toc, dict.fromkeys(functions, toc)))
        # its section table marks the descriptors as code as well, though they lie among the data
        elf = bytearray(make_elf([NOP, BLR] * 3, data))
        struct.pack_into(">Q", elf, 40, len(elf))
        struct.pack_into(">HH", elf, 58, 64, 2)
        sections = b"".join(struct.pack(">IIQQQQ24x", 0, 1, 7, at, offset, size) for at, offset, size in ((CODE, 0x1000, 24), (DATA + 16, 0x3010, 72)))
        p = ps3_program.read_program(bytes(elf) + sections)
        self.assertEqual((p.code, p.toc, p.functions), ([(CODE, CODE + 24)], toc, dict.fromkeys(functions, toc)))


class SurveyTest(unittest.TestCase):
    def imports(self, at):
        """Two libraries wanted: one known function and one unknown; the list starts at `at`."""
        names, numbers = at + 0x60, at + 0x80
        records = b"".join(struct.pack(">IHHIIIII4I", 0x2C000001, 9, count, 0, 0, name, ids, 0, 0, 0, 0, 0)
                           for count, name, ids in ((2, names, numbers), (1, names + 10, numbers + 8)))
        return records.ljust(0x60, b"\0") + b"cellSpurs\0sys_io\0".ljust(0x20, b"\0") + struct.pack(">3I", 0xCA4C4600, 0x12345678, 0x1CF98800)

    def test_program(self):
        at = DATA + 0x40
        data = START.ljust(0x10, b"\0") + struct.pack(">8I", 0x28, 0x1B434CEC, 0x330000, 0, 0, 0, at, at + 0x58)
        data = data.ljust(0x40, b"\0") + self.imports(at)
        spu = bytearray(struct.pack(">4sBBBB8xHHIIIIIHHHHHH", b"\x7fELF", 1, 2, 1, 0, 2, 23, 1, 0, 52, 0, 0, 52, 32, 1, 0, 0, 0))
        spu += struct.pack(">8I", 1, 84, 0, 0, 8, 8, 5, 16) + bytes(8)
        data += bytes(-len(data) % 4) + bytes(spu) + b"\x7fELF\x01\x02\x01"
        elf = make_elf([BLR], data, headers=[(0x60000002, 4, 0x3010, DATA + 0x10, 0, 0x28, 0x28)])
        r = survey.survey(elf, survey.read_names())
        self.assertEqual(r["kind"], "program")
        self.assertEqual(r["imports"]["cellSpurs"], [{"number": "CA4C4600", "name": "spursFinalize"}, {"number": "12345678", "name": None}])
        self.assertEqual([f["number"] for f in r["imports"]["sys_io"]], ["1CF98800"])
        self.assertTrue(r["spurs"]["used"])
        self.assertEqual([(p["size"], p["entry"]) for p in r["spu_programs"]], [(92, 0)])
        self.assertIn("cellSpurs (2): spursFinalize, 12345678", survey.as_text("x", r, False))

    def test_module(self):
        at = DATA + 0x40
        info = struct.pack(">HBB28sI4I", 0, 1, 1, b"test", 0, 0, 0, at, at + 0x58)
        r = survey.survey(make_elf([BLR, 0, *struct.unpack(f">{len(info) // 4}I", info)], bytes(0x40) + self.imports(at), kind=0xFFA4, physical=0x1008),
                          survey.read_names())
        self.assertEqual((r["kind"], sorted(r["imports"])), ("module", ["cellSpurs", "sys_io"]))

    def test_damaged_imports(self):
        # 200 libraries that each want 65,535 functions from memory the file doesn't fill
        at, room = DATA + 0x40, DATA + 0x40 + 200 * 0x2C
        record = struct.pack(">IHHIIIII4I", 0x2C000001, 9, 65535, 0, 0, DATA + 8, room, 0, 0, 0, 0, 0)
        data = START.ljust(0x10, b"\0") + struct.pack(">8I", 0x28, 0x1B434CEC, 0x330000, 0, 0, 0, at, room)
        elf = bytearray(make_elf([BLR], data.ljust(0x40, b"\0") + record * 200, headers=[(0x60000002, 4, 0x3010, DATA + 0x10, 0, 0x28, 0x28)]))
        struct.pack_into(">Q", elf, 64 + 56 + 40, 0x1000000)  # 16 MiB in memory
        found = survey.read_imports(ps3_program.read_program(bytes(elf)))
        self.assertLessEqual(sum(map(len, found.values())), len(elf) // 4)
        # and 200 that all want the same 5,000
        record = struct.pack(">IHHIIIII4I", 0x2C000001, 9, 5000, 0, 0, DATA + 8, room, 0, 0, 0, 0, 0)
        elf = make_elf([BLR], data.ljust(0x40, b"\0") + record * 200 + bytes(20000), headers=[(0x60000002, 4, 0x3010, DATA + 0x10, 0, 0x28, 0x28)])
        found = survey.read_imports(ps3_program.read_program(elf))
        self.assertLessEqual(sum(map(len, found.values())), len(elf) // 4)

    @staticmethod
    def spu(parts, table=52, count=None):
        head = struct.pack(">4sBBBB8xHHIIIIIHHHHHH", b"\x7fELF", 1, 2, 1, 0, 2, 23, 1, 0, table, 0, 0, 52, 32, count or len(parts), 0, 0, 0)
        return head + b"".join(struct.pack(">8I", *p) for p in parts) + bytes(8 * bool(parts))

    def test_impossible_spu_programs(self):
        good = (1, 116, 0, 0, 8, 8, 5, 16)
        self.assertEqual(len(survey.find_spu_programs(self.spu([good, (1, 116, 0x100, 0, 8, 8, 5, 16)]))), 1)
        for what, part in (("past its memory", (1, 116, 0x3FFFC, 0, 8, 8, 5, 16)), ("more in the file", (1, 116, 0x100, 0, 8, 4, 5, 16)),
                           ("on top of the first", (1, 116, 4, 0, 8, 8, 5, 16))):
            self.assertEqual(survey.find_spu_programs(self.spu([good, part])), [], what)
        half = bytearray(self.spu([(1, 84, 0, 0, 8, 8, 5, 16)]))
        self.assertEqual(len(survey.find_spu_programs(bytes(half))), 1)
        half[17] = 1  # the compiler's half-finished files have the same head but are no programs
        self.assertEqual(survey.find_spu_programs(bytes(half)), [])

    def test_many_headers_with_one_table(self):
        n, parts = 1000, 65535
        data = b"".join(self.spu([], (n - k) * 52, parts) for k in range(n)) + bytes(32 * parts)
        started = time.process_time()
        self.assertEqual(survey.find_spu_programs(data), [])
        self.assertLess(time.process_time() - started, 4)  # (0.05 s; 13 s without the limit)

    def test_far_part_of_an_spu_program(self):
        first = self.spu([(1, 116, 0, 0, 8, 8, 5, 16), (1, 0x7FFFFFF0, 0x1000, 0x1000, 0, 16, 6, 16)])
        found = survey.find_spu_programs(first + self.spu([(1, 84, 0, 0, 8, 8, 5, 16)]))
        self.assertEqual([(o, s) for o, s, _ in found], [(0, len(first)), (len(first), 92)])

    def test_name_list(self):
        names = survey.read_names()
        self.assertGreater(len(names), 1000)
        self.assertTrue(all(re.fullmatch(r"\w+", n) for n in names.values()))


GCC = shutil.which("powerpc64-linux-gnu-gcc")
QEMU = shutil.which("qemu-ppc64") or shutil.which("qemu-ppc64-static")
CXX = cxx_compiler.find_cxx()


@unittest.skipUnless(GCC and QEMU and CXX, "needs powerpc64-linux-gnu-gcc, qemu-ppc64 and a C++ compiler")
class WholeProgramTest(unittest.TestCase):
    """What a program prints has to be the same three ways: under QEMU, interpreted, translated."""

    def compare(self, name, options, most_interpreted):
        with tempfile.TemporaryDirectory() as folder:
            t = pathlib.Path(folder)
            elf = t / "program.elf"
            subprocess.run([GCC, *options, "-mcpu=cell", "-maltivec", "-ffreestanding", "-fno-tree-loop-distribute-patterns", "-nostdlib", "-static",
                            "-fno-stack-protector", "-fno-pic", "-no-pie", "-o", str(elf), str(ROOT / "tools/ps3_test/programs" / f"{name}.c")], check=True)
            want = subprocess.run([QEMU, "-cpu", "power8", str(elf)], capture_output=True, timeout=120)
            self.assertIn(want.returncode, (0, 42), want.stderr)
            self.assertGreater(want.stdout.count(b"\n"), 5)
            _, files = ppu_translate.translate(ps3_program.read_program(elf.read_bytes()), t / "code", per_file=10)
            run = ROOT / "runtime/ps3/ppu"
            subprocess.run([*CXX, "-std=c++20", "-O1", "-DPS3_TRANSLATED", f"-I{run}", "-o", str(t / "run"), str(ROOT / "tools/ps3_test/ppu_programs.cpp"),
                            str(run / "ppu_run.cpp"), *map(str, files)], check=True)
            counted = set()
            for how in ([], ["--translated"]):
                got = subprocess.run([str(t / "run"), str(elf), *how], capture_output=True, timeout=300)
                self.assertEqual((got.stdout, got.returncode), (want.stdout, want.returncode), f"{name} {options} {how}")
                interpreted, count = map(int, re.search(rb"interpreted (\d+) counted (\d+)", got.stderr).groups())
                counted.add(count)
                if how:
                    self.assertLessEqual(interpreted, most_interpreted)
                else:
                    self.assertGreater(interpreted, 100000)
            self.assertEqual(len(counted), 1, "guest time is the same, translated or not")

    def test_flow(self):
        self.compare("flow", ["-O2"], 100)

    def test_flow_small(self):
        self.compare("flow", ["-Os"], 100)

    def test_flow_without_copies(self):
        # as if there were too much shared code from the start: every shared place a function of its own
        with unittest.mock.patch.object(ppu_translate, "MOST_COPIES", 0):
            self.compare("flow", ["-O2"], 100)

    def test_numbers(self):
        self.compare("numbers", ["-O2"], 0)

    def test_numbers_unrolled(self):
        self.compare("numbers", ["-O3", "-funroll-loops"], 0)


@unittest.skipUnless(CXX, "needs a C++ compiler")
class LibraryTest(unittest.TestCase):
    """What every program's code library brings along (runtime/ps3/ppu/ppu_library.cpp and kit) and how it is loaded (lv2_code.cpp): each
    instruction calculates there as in the interpreter, which ppu_cases compares with the referee. On every system the
    PS3 is built for."""

    @unittest.skipIf(sys.platform == "darwin", "the PS3 isn't built for a Mac, and tools/ps3/build_game.py makes no library for one")
    def test_every_instruction(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
            t = pathlib.Path(folder)
            cases = t / "cases.exe"
            sources = ("tools/ps3_test/ppu_cases.cpp", "tools/ps3_test/file_test.cpp", "runtime/ps3/loader/ps3_file.cpp", "runtime/ps3/loader/sfo.cpp",
                       "runtime/ps3/ppu/ppu_run.cpp", "runtime/ps3/lv2/lv2_code.cpp")
            subprocess.run([*CXX, "-std=c++20", "-O1", "-ffp-contract=off", "-DPS3_LIBRARY", "-o", str(cases), *(str(ROOT / s) for s in sources),
                            *([] if os.name == "nt" else ["-ldl"])], check=True)
            words = [int(line.split()[0], 16) for line in subprocess.run([str(cases), "--words"], capture_output=True, check=True).stdout.decode().splitlines()]
            self.assertGreater(len(words), 2000)
            program, library, places = t / "program.elf", t / build_game.LIBRARY, t / "places.txt"
            program.write_bytes(make_elf([BLR, 0, 0, 0] + [w for word in words for w in (word, BLR, 0, 0)], START))
            first = CODE + 16
            places.write_text("".join(f"{first + 16 * k:X}\n" for k in range(len(words))))
            build_game.build(program, library, missed=places)
            r = subprocess.run([str(cases), "--library", str(library), str(program), f"{first:X}"], capture_output=True, timeout=300)
            self.assertEqual(r.returncode, 0, r.stdout.decode()[:4000])
            self.assertIn(f"PPU library: {len(words)} instructions", r.stdout.decode())
            # the very same size, but one byte is another: not the program this was made from
            changed = bytearray(program.read_bytes())
            changed[-1] ^= 1
            program.write_bytes(changed)
            r = subprocess.run([str(cases), "--library", str(library), str(program), f"{first:X}"], capture_output=True, timeout=300)
            self.assertEqual((r.returncode, r.stdout.decode().strip()), (1, "FAIL: The game's code was built from another program file. Build the game again."))


if __name__ == "__main__":
    unittest.main()
