# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for the PlayStation 2's build step in the hub (tools/library_cores/core_ps2.py), on a program put together here:
  * the files it names are all that is needed: the library is built from a copy of just these, without any C or C++ library, and hands
    its code over (skipped without clang++);
  * the stand-ins for C++ headers (runtime/ps2/kit) do what the real ones do;
  * a file that isn't a program is refused with a sentence.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import ctypes
import importlib.util
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
import unittest.mock

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROOT = os.path.dirname(TOOLS)
sys.path[:0] = [os.path.join(TOOLS, "ps2"), TOOLS, os.path.join(TOOLS, "tests")]
from cxx_compiler import find_cxx  # noqa: E402
from test_ps2_translate import sample  # noqa: E402

spec = importlib.util.spec_from_file_location("core_ps2", os.path.join(TOOLS, "library_cores", "core_ps2.py"))
core_ps2 = importlib.util.module_from_spec(spec)
spec.loader.exec_module(core_ps2)
CORE = core_ps2.CORE

KIT = """
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <type_traits>
constexpr bool Turned(int n, int by)
{
    int a[8] = {0, 1, 2, 3, 4, 5, 6, 7};
    std::rotate(a, a + by, a + n);
    for (int k = 0; k < 8; k++)
        if (a[k] != (k < n ? (k + by) % n : k))
            return false;
    return true;
}
constexpr bool AllTurned()
{
    for (int n = 1; n <= 8; n++)
        for (int by = 0; by <= n; by++)
            if (!Turned(n, by))
                return false;
    return true;
}
static_assert(AllTurned());
static_assert(std::max(2, 3) == 3 && std::max(3, 2) == 3 && std::min(2, 3) == 2 && std::min(3, 2) == 2 && std::min<int64_t>(-1, 1) == -1);
static_assert(std::max({1, 5, 3}) == 5 && std::max({7, 5, 3}) == 7 && std::max({1, 2, 3}) == 3 && std::max({4}) == 4);
static_assert(std::is_void_v<void> && !std::is_void_v<int> && !std::is_void_v<void*>);
"""


def clang():
    cxx = find_cxx()
    return None if not cxx or "g++" in os.path.basename(cxx[0]).replace("clang++", "") else cxx


class PS2Library(ctypes.Structure):  # (the beginning of runtime/ps2/ps2_game.h's)
    _fields_ = [("abi", ctypes.c_uint32), ("state", ctypes.c_uint32), ("count", ctypes.c_uint32), ("pieces", ctypes.c_void_p), ("unit", ctypes.c_uint32), ("parts", ctypes.c_uint32)]


class LibraryTest(unittest.TestCase):
    @unittest.skipIf(sys.platform == "darwin", "the PlayStation 2 isn't in the program on macOS yet (cmake/library_consoles.cmake), and Apple's linker "
                     "takes no -z defs")
    def test_built_from_its_own_files_alone(self):
        cxx = clang()
        if not cxx:
            self.skipTest("no clang++")
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:  # (Windows keeps a loaded library's file)
            for name in CORE["files"]:
                to = os.path.join(d, "kit", *name.split("/"))
                os.makedirs(os.path.dirname(to), exist_ok=True)
                shutil.copy(os.path.join(ROOT, *name.split("/")), to)
            elf, out = os.path.join(d, "rom.bin"), os.path.join(d, "game.dll")
            with open(elf, "wb") as f:
                f.write(sample(1).elf())
            env = {k: v for k, v in os.environ.items() if k != "PYTHONPATH"}
            r = subprocess.run([sys.executable, os.path.join(d, "kit", "tools", "ps2", "build_library.py"), elf, out, "--clang", *cxx],
                               capture_output=True, text=True, env=env)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            get = ctypes.CDLL(out).recomp_ps2_game
            get.restype = ctypes.POINTER(ctypes.c_uint32 * 3)
            abi, state, pieces = get(1).contents
            self.assertEqual((abi, pieces), (4, 1))
            self.assertGreater(state, 512)  # (32 registers of 16 bytes at least)

    def found(self, *blocks):
        """A found_code.bin (runtime/ps2/found_code.h): (address, {offset: words}, entries) each."""
        out = b"PS2F" + struct.pack("<2I", 1, len(blocks))
        for address, words, entries in blocks:
            code = bytearray(64 << 10)
            for at, w in words.items():
                struct.pack_into(f"<{len(w)}I", code, at, *w)
            out += struct.pack(f"<{2 + len(entries)}I", address, len(entries), *entries) + code
        return out

    @staticmethod
    def pieces(files):
        return re.findall(r"&mips_piece_(\w+)", files["library.cpp"])

    FIVE, SIX = (0x24020005, 0x03E00008, 0), (0x24020006, 0x03E00008, 0)  # li v0, 5 (6); jr ra; nop

    def test_code_found_while_playing(self):
        import build_library
        elf = sample(1).elf()
        plain, _ = build_library.generate(elf)
        self.assertEqual(self.pieces(plain), ["main"])
        # Two blocks side by side: a function that begins in the first runs over into the second. Another version of the second, later.
        over = (0x24420001, 0x24420001, 0x03E00008, 0)
        good = self.found((0x200000, {0x100: self.FIVE, 0xFFF8: over[:2]}, (0x200100, 0x20FFF8)), (0x210000, {0: over[2:], 0x40: self.FIVE}, (0x210040,)),
                          (0x210000, {0x40: self.SIX}, (0x210040,)))
        files, facts = build_library.generate(elf, good)
        self.assertEqual(self.pieces(files), ["main", "found0", "found1"])
        code = "".join(t for n, t in files.items() if n.startswith("found0_code"))
        for start in ("00200100", "0020FFF8", "00210040"):
            self.assertIn(f"void mips_found0_{start}(", code)
        self.assertNotIn("found1_00200100", "".join(files.values()))
        self.assertEqual(facts["functions found while playing"], 4)
        # A file that isn't one, or is cut off: as if there were none.
        for bad in (b"", b"PS2F", b"PS2F" + bytes(8), good[:-1], good[:20], b"PS2F" + struct.pack("<2I", 3, 1), self.found((0x200004, {}, ())), self.found((0x2000000, {}, ())),
                    b"PS2F" + struct.pack("<4I", 1, 0xFFFFFFFF, 0x200000, 0xFFFFFFFF)):
            self.assertEqual(build_library.generate(elf, bad), (plain, build_library.generate(elf)[1]))
        # The hub's build step takes it from beside the list of what was missed.
        with tempfile.TemporaryDirectory() as d:
            missed, out = os.path.join(d, "missed_code.txt"), os.path.join(d, "out")
            os.makedirs(out)
            with open(os.path.join(d, "found_code.bin"), "wb") as f:
                f.write(good)
            for given, there in ((missed, True), (None, False)):
                files = core_ps2.recompile(elf, out, given)
                self.assertEqual(any(os.path.basename(f) == "found0_table.cpp" for f in files), there)
        if sys.platform == "darwin":
            self.skipTest("no PlayStation 2 library on macOS (as above)")
        cxx = clang()
        if not cxx:
            self.skipTest("no clang++")
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:
            rom, more, lib = (os.path.join(d, n) for n in ("rom.bin", "found_code.bin", "game.dll"))
            for name, data in ((rom, elf), (more, good)):
                with open(name, "wb") as f:
                    f.write(data)
            r = subprocess.run([sys.executable, os.path.join(TOOLS, "ps2", "build_library.py"), rom, lib, "--found", more, "--clang", *cxx], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            get = ctypes.CDLL(lib).recomp_ps2_game
            get.restype = ctypes.POINTER(ctypes.c_uint32 * 3)
            self.assertEqual(get(1).contents[2], 3)

    def found_with_programs(self, *programs, blocks=0):
        """The same with vector unit programs: (unit, start, [(address, bytes)], where jumps by a register went ...) each."""
        head = self.found((0x200000, {0x100: self.FIVE}, (0x200100,))) if blocks else self.found()
        head = head[:4] + struct.pack("<I", 2) + head[8:] + struct.pack("<I", len(programs))
        return head + b"".join(struct.pack("<4I", unit, start, len(spans), len(jumps)) + b"".join(struct.pack("<2I", a, len(d)) for a, d in spans) + struct.pack(f"<{len(jumps)}I", *jumps) + b"".join(d for _, d in spans)
                               for unit, start, spans, *jumps in programs)

    @unittest.skipIf(sys.platform == "darwin", "no PlayStation 2 library on macOS (as above)")
    def test_the_hubs_way(self):
        """tools/build_rom_code.py from the program file to the library: without found code, again, with found code of both kinds, and with a program more."""
        import build_game_dll
        import build_rom_code
        try:
            llvm = build_game_dll.find_llvm(None)
        except SystemExit:
            self.skipTest("no clang")
        if not all(os.path.exists(build_game_dll.tool(llvm, t)[1]) for t in ("clang", "lld-link" if os.name == "nt" else "ld.lld")):
            self.skipTest("no clang and lld")
        nop, end = (0x8000033C, 0x2FF), (0x8000033C, 0x400002FF)
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:  # (Windows keeps a loaded library's file)
            rom, missed, found, status = (os.path.join(d, n) for n in ("rom.bin", "missed_code.txt", "found_code.bin", "status"))
            with open(rom, "wb") as f:
                f.write(sample(1).elf())
            open(missed, "w").close()
            def go(name):
                """How many files were compiled, how many pieces and vector unit libraries it holds. (Another name each time: a loaded library stays loaded.)"""
                out = os.path.join(d, name)
                r = subprocess.run([sys.executable, os.path.join(TOOLS, "build_rom_code.py"), "--core", "core_ps2", "--rom", rom, "--out", out, "--missed", missed, "--work", os.path.join(d, "work"),
                                    "--status", status, "--llvm", llvm], capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                with open(status, encoding="utf-8") as f:
                    self.assertTrue(f.read().startswith("ok "))
                self.assertTrue(build_rom_code.holds_stamp(out, "core_ps2"))
                get = ctypes.CDLL(out).recomp_ps2_game
                get.restype = ctypes.POINTER(PS2Library)
                return int(re.search(r"compiling (\d+) of", r.stdout)[1]), get(0).contents.count, get(0).contents.parts
            files, pieces, parts = go("a.dll")
            self.assertTrue(files > 3 and (pieces, parts) == (1, 0))
            self.assertEqual(go("b.dll"), (0, 1, 0))
            programs = [(1, 0, [(0, struct.pack("<6I", *nop, *end, *nop))])]
            with open(found, "wb") as f:
                f.write(self.found_with_programs(*programs, blocks=1))
            more, pieces, parts = go("c.dll")
            self.assertEqual(pieces, 2)
            self.assertIn(parts, (0, 1))  # (0: a PC without AVX2)
            programs.append((1, 0x100, [(0x100, struct.pack("<8I", *nop, *nop, *end, *nop))]))
            with open(found, "wb") as f:
                f.write(self.found_with_programs(*programs, blocks=1))
            self.assertLessEqual(go("d.dll")[0], 2)  # the bodies and the tables; the found piece is as it was

    def test_the_hub_says_which_version(self):
        """The hub's build step hands over the stamp of its files, so that an update compiles everything again."""
        import build_library
        import build_rom_code
        seen = []
        def compile_all(sources, objs, command, jobs, version="", **_):
            seen.append(version)
            return None, "stop here"
        with tempfile.TemporaryDirectory() as d, unittest.mock.patch.object(build_library, "compile_all", compile_all):
            rom = os.path.join(d, "rom.bin")
            with open(rom, "wb") as f:
                f.write(sample(1).elf())
            for stamp in ("one", "two"):
                core_ps2.build(build_rom_code.Job(rom, os.path.join(d, "out"), os.path.join(d, "work"), None, d, "linux", 1, lambda *a: None, stamp))
        self.assertEqual(seen, ["one", "two"])

    def test_vector_unit_programs(self):
        import build_library
        elf = sample(1).elf()
        nop, end = (0x8000033C, 0x2FF), (0x8000033C, 0x400002FF)
        code = struct.pack("<6I", *nop, *end, *nop)
        file = self.found_with_programs
        two = [(1, 0x40, [(0x40, code)]), (0, 0x80, [(0x80, code[:8]), (0x88, code[8:])])]
        for blocks in (0, 1):
            files, facts = build_library.generate(elf, file(*two, two[0], (1, 0, [(0, b"\xff" * 16)]), blocks=blocks))  # (one twice, one that is no program)
            self.assertEqual(facts["vector unit programs found while playing"], 2)
            self.assertIn("Piece p0_u1_0040 =", files["vu_programs0.cpp"])
            self.assertIn("Piece p1_u0_0080 =", files["vu_programs0.cpp"])
            self.assertIn("{&vu_programs0}", files["library.cpp"])
        many = build_library.generate(elf, file(*[(1, 8 * n, [(8 * n, code)]) for n in range(20)]))[0]
        self.assertEqual("".join(t for n, t in many.items() if n.startswith("vu_bodies")).count("static bool"), 3)  # (twenty times the same, elsewhere: the block, and its two parts alone)
        # Where a jump by a register goes: nothing says it but what was seen while playing.
        far = [(0x40, struct.pack("<4I", 0x48000000 | 3 << 11, 0x2FF, *nop)), (0x200, code)]
        for jumps, there in (((), False), ((0x200,), True)):
            text = build_library.generate(elf, file((1, 0x40, far, *jumps)))[0]["vu_programs0.cpp"]
            self.assertEqual("{0x0200, " in text.split("_ways[]")[1].split(";")[0], there)
        good = file(*two)
        for bad in (good[:-1], good[:30], file((2, 0, [(0, code)])), file((0, 0, [(0xFF8, code)])), file((1, 0, []))):
            self.assertFalse("vu_programs0.cpp" in build_library.generate(elf, bad)[0])
        if sys.platform == "darwin":
            self.skipTest("no PlayStation 2 library on macOS (as above)")
        cxx = clang()
        if not cxx:
            self.skipTest("no clang++")
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:
            rom, more, lib = (os.path.join(d, n) for n in ("rom.bin", "found_code.bin", "game.dll"))
            for name, data in ((rom, elf), (more, good)):
                with open(name, "wb") as f:
                    f.write(data)
            r = subprocess.run([sys.executable, os.path.join(TOOLS, "ps2", "build_library.py"), rom, lib, "--found", more, "--clang", *cxx], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            get = ctypes.CDLL(lib).recomp_ps2_game
            get.restype = ctypes.POINTER(PS2Library)
            self.assertEqual((get(4).contents.abi, get(4).contents.parts), (4, 1))

    @staticmethod
    def large_programs(count, seed=0):
        """Programs that fill unit 1's memory, each instruction different, with branches: far more than a game's."""
        import vu_translate
        out = []
        for n in range(count):
            rng, pairs = random.Random(seed + n), []
            for at in range(2046):
                upper = 0x28 | rng.randrange(1, 32) << 6 | rng.randrange(32) << 11 | rng.randrange(32) << 16 | 15 << 21
                lower = 0x8000033C if at % 6 != 4 else 0x29 << 25 | rng.randrange(1, 16) << 16 | rng.randrange(1, 16) << 11 | rng.randrange(-60, 60) & 0x7FF
                pairs += [lower, upper]
            out.append(vu_translate.Program(struct.pack("<4092I", *pairs) + struct.pack("<4I", 0x8000033C, 0x400002FF, 0x8000033C, 0x2FF), 1, 0))
        return out

    def test_files_are_filled_by_size(self):
        """However large the programs are, no file holds more than the compiler can do on a small PC, and nothing is left out."""
        import build_library
        import vu_translate
        programs = self.large_programs(8)
        self.assertGreater(sum(len(p.blocks) for p in programs), 5000)
        files, _ = build_library.vu_files(programs)
        pairs, all_of_them = [], 0
        for name, text in files.items():
            if name.startswith("vu_bodies"):
                pairs.append(sum(map(int, re.findall(r"// unit \d, (\d+) pairs", text))))
                all_of_them += text.count("static bool")
        self.assertLessEqual(max(pairs), build_library.VU_MOST)
        self.assertEqual(sum(pairs), sum(vu_translate.bodies(programs).values()))
        self.assertEqual(all_of_them, len(vu_translate.bodies(programs)))
        # One program more: the other files stay as they are, and needn't be compiled again.
        more, _ = build_library.vu_files(programs + self.large_programs(1, 100))
        bodies = {n: t for n, t in files.items() if n.startswith("vu_bodies")}
        self.assertLessEqual(sum(more.get(n) != t for n, t in bodies.items()), 1)

    def test_no_end_to_programs(self):
        """A damaged file can't keep the build busy for ever."""
        import build_library
        p = self.large_programs(1)[0]
        memory = b"".join(struct.pack("<2I", x.lo, x.up) for x in p.pairs)
        with unittest.mock.patch.object(build_library, "VU_FAR_TOO_MANY", 1000), \
                unittest.mock.patch.object(build_library, "read_found_vu", lambda data: [(1, 8 * n, memory, ()) for n in range(50)]):
            self.assertEqual(len(build_library.vu_programs(b"")), 1)

    def test_compiles_by_memory(self):
        """One compile may always run. Another starts only when its memory is there now, counting what the ones just begun will still take."""
        import build_library
        free, now = [0], [100.0]
        turns = build_library.Turns(lambda: free[0], lambda: now[0])
        need, spare = 200 << 20, build_library.Turns.SPARE
        turns.begin("a", need)  # (however little there is)
        free[0] = need + spare
        self.assertFalse(turns.fits(need))      # that is what a will take
        now[0] += build_library.Turns.GROWS
        self.assertTrue(turns.fits(need))       # it has it by now
        free[0] -= 1
        self.assertFalse(turns.fits(need))
        begun = threading.Event()
        def second():
            turns.begin("b", need)
            begun.set()
        t = threading.Thread(target=second)
        t.start()
        self.assertFalse(begun.wait(0.6))
        turns.end("a")
        self.assertTrue(begun.wait(30))
        t.join()
        turns.free = lambda: None  # (a system that doesn't say: as many as there are jobs)
        self.assertTrue(turns.fits(1 << 60))
        if sys.platform == "darwin":  # (it doesn't say)
            self.assertIsNone(build_library.free_memory())
        else:
            self.assertGreater(build_library.free_memory(), 1 << 20)

    def test_what_fails_is_left_out(self):
        """Found code the compiler can't do never fails the build; the program's own code does. What was done isn't done again, what was left out is."""
        import build_library
        with tempfile.TemporaryDirectory() as d:
            work, objs = os.path.join(d, "work"), os.path.join(d, "objs")
            os.makedirs(work)
            sources = [os.path.join(work, n) for n in ("main_code_0.cpp", "found0_code_0.cpp", "found0_table.cpp", "found1_code_0.cpp", "vu_bodies_1.cpp", "vu_bodies_2.cpp", "vu_programs0.cpp", "library.cpp")]
            for s in sources:
                open(s, "w").close()
            calls, breaks = [], lambda name, extra: False
            def run(command, **_):
                obj, source = command[command.index("-o") + 1], command[command.index("-c") + 1]
                name, extra = os.path.basename(source), command[1:command.index("-MD")]
                calls.append((name, *extra))
                if breaks(name, extra):
                    return subprocess.CompletedProcess(command, 1, "", "out of memory")
                with open(obj, "w") as f:
                    f.write(" ".join(extra))
                with open(obj[:-4] + ".d", "w") as f:
                    f.write(f"x: {source}")
                return subprocess.CompletedProcess(command, 0, "", "")
            said = []
            def go(version="1"):
                calls.clear(), said.clear()
                objects, problem = build_library.compile_all(sources, objs, lambda source: ["cc"], 3, version, said.append, run=run)
                return problem or sorted(os.path.basename(o)[:-6] for o in objects)
            names = sorted(os.path.basename(s)[:-4] for s in sources)
            everything = ("-DVU_PARTS=3", "-DVU_PARTS=12", "-DVU_PARTS=0")
            # Half of one file works, nothing of another, and one file of a found piece doesn't: the piece goes, with its other files.
            breaks = lambda name, extra: name == "vu_bodies_1.cpp" and "-DVU_PARTS=12" not in extra or name == "vu_bodies_2.cpp" and "-DVU_PARTS=0" not in extra or name == "found0_code_0.cpp"
            self.assertEqual(go(), [n for n in names if not n.startswith("found0")])
            self.assertEqual([c[1] for c in calls if c[0] == "vu_bodies_2.cpp" and c[1:]], list(everything))
            self.assertIn(("found0_code_0.cpp", "-O1"), calls)
            self.assertEqual(calls[-1], ("library.cpp", "-DWITHOUT_found0"))
            self.assertTrue(any("vu_bodies_2.cpp" in t and "out of memory" in t for t in said) and any("found0: left out" in t for t in said), said)
            breaks = lambda name, extra: False
            self.assertEqual(go(), names)
            self.assertEqual(sorted(calls), [("found0_code_0.cpp",), ("library.cpp",), ("vu_bodies_1.cpp",), ("vu_bodies_2.cpp",)])
            # Another version of RecompArch: nothing is kept, however old its files are. Then the same version again: only library.cpp.
            self.assertEqual(go("2"), names)
            self.assertEqual(len(calls), len(sources))
            self.assertEqual((go("2"), calls), (names, [("library.cpp",)]))
            breaks = lambda name, extra: name == "main_code_0.cpp"
            os.remove(os.path.join(objs, "main_code_0.cpp.o"))
            self.assertIn("out of memory", go("2"))

    def test_left_out_bodies_are_holes(self):
        """A file of bodies compiled in parts still offers all of its table; where a body is missing there is a hole, and vu_built.h steps the block."""
        import build_library
        cxx = clang()
        if not cxx:
            self.skipTest("no clang++")
        files, _ = build_library.vu_files(self.large_programs(1))
        name = next(n for n in files if n.startswith("vu_bodies"))
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, name), "w", encoding="utf-8") as f:
                f.write(files[name])
            count = files[name].count("static bool")
            self.assertEqual(count % 4, 0)  # (108: whoever changes the made-up program looks here)
            for parts, there in (("0", 0), ("3", count // 2), ("12", count // 2)):
                r = subprocess.run([*cxx, *build_library.FLAGS, "-O0", f"-DVU_PARTS={parts}", *(f"-I{os.path.join(ROOT, 'runtime', *p)}" for p in ((), ("ps2", "kit"), ("mips",))),
                                    "-S", "-emit-llvm", os.path.join(d, name), "-o", os.path.join(d, "x.ll")], capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr[-2000:])
                with open(os.path.join(d, "x.ll"), encoding="utf-8") as f:
                    lines = f.readlines()
                self.assertTrue(any(line.startswith("@") and name[:-4] in line.split("=")[0] for line in lines))
                self.assertEqual(sum(line.startswith("define ") and name[:-4] + "_" in line for line in lines), there, parts)

    def test_stand_ins(self):
        cxx = clang()
        if not cxx:
            self.skipTest("no clang++")
        flags = [f for f in CORE["flags"] if f.endswith("kit")]
        self.assertEqual(len(flags), 1)
        r = subprocess.run([*cxx, "-std=gnu++20", "-ffreestanding", "-nostdlibinc", "-nostdinc++", "-fno-exceptions", "-fno-rtti", "-Wall", "-Werror",
                            "-fsyntax-only", *flags, "-x", "c++", "-"], input=KIT, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_recompile(self):
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "main_code_99.cpp"), "w") as f:
                f.write("left from a bigger program")
            files = core_ps2.recompile(sample(1).elf(), d, None)
            self.assertTrue(all(os.path.isfile(f) and f.endswith(".cpp") for f in files))
            self.assertEqual({os.path.basename(f) for f in files if os.path.dirname(f) == d}, {n for n in os.listdir(d) if n.endswith(".cpp")})
            self.assertNotIn("main_code_99.cpp", os.listdir(d))
            for bad in (b"", b"\x7fELF" + bytes(48), struct.pack("<4I", 1, 2, 3, 4) * 16):
                with self.assertRaises(OSError) as e:
                    core_ps2.recompile(bad, d, None)
                self.assertTrue(str(e.exception))


if __name__ == "__main__":
    unittest.main()
