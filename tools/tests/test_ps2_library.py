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
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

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


class LibraryTest(unittest.TestCase):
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
            self.assertEqual((abi, pieces), (2, 1))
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

    FIVE, SIX = (0x24020005, 0x03E00008, 0), (0x24020006, 0x03E00008, 0)  # li v0, 5 (6); jr ra; nop

    def test_code_found_while_playing(self):
        import build_library
        elf = sample(1).elf()
        plain, _ = build_library.generate(elf)
        self.assertIn("{&mips_piece_main}", plain["library.cpp"])
        # Two blocks side by side: a function that begins in the first runs over into the second. Another version of the second, later.
        over = (0x24420001, 0x24420001, 0x03E00008, 0)
        good = self.found((0x200000, {0x100: self.FIVE, 0xFFF8: over[:2]}, (0x200100, 0x20FFF8)), (0x210000, {0: over[2:], 0x40: self.FIVE}, (0x210040,)),
                          (0x210000, {0x40: self.SIX}, (0x210040,)))
        files, facts = build_library.generate(elf, good)
        self.assertIn("{&mips_piece_main, &mips_piece_found0, &mips_piece_found1}", files["library.cpp"])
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

    def test_vector_unit_programs(self):
        import build_library
        elf = sample(1).elf()
        nop, end = (0x8000033C, 0x2FF), (0x8000033C, 0x400002FF)
        code = struct.pack("<6I", *nop, *end, *nop)
        def file(*programs, blocks=0):
            head = self.found((0x200000, {0x100: self.FIVE}, (0x200100,))) if blocks else self.found()
            head = head[:4] + struct.pack("<I", 2) + head[8:] + struct.pack("<I", len(programs))
            return head + b"".join(struct.pack("<4I", unit, start, len(spans), len(jumps)) + b"".join(struct.pack("<2I", a, len(d)) for a, d in spans) + struct.pack(f"<{len(jumps)}I", *jumps) + b"".join(d for _, d in spans)
                                   for unit, start, spans, *jumps in programs)
        two = [(1, 0x40, [(0x40, code)]), (0, 0x80, [(0x80, code[:8]), (0x88, code[8:])])]
        for blocks in (0, 1):
            files, facts = build_library.generate(elf, file(*two, two[0], (1, 0, [(0, b"\xff" * 16)]), blocks=blocks))  # (one twice, one that is no program)
            self.assertEqual(facts["vector unit programs found while playing"], 2)
            self.assertIn("p0_u1_0040_run", files["vu_programs0.cpp"])
            self.assertIn("p1_u0_0080_run", files["vu_programs0.cpp"])
            self.assertIn("{&vu_programs0}", files["library.cpp"])
        many = build_library.generate(elf, file(*[(1, 8 * n, [(8 * n, code)]) for n in range(20)]))[0]
        self.assertEqual(sorted(n for n in many if n.startswith("vu_")), ["vu_programs0.cpp", "vu_programs1.cpp", "vu_programs2.cpp"])
        # Where a jump by a register goes: nothing says it but what was seen while playing.
        far = [(0x40, struct.pack("<4I", 0x48000000 | 3 << 11, 0x2FF, *nop)), (0x200, code)]
        for jumps, there in (((), False), ((0x200,), True)):
            text = build_library.generate(elf, file((1, 0x40, far, *jumps)))[0]["vu_programs0.cpp"]
            self.assertEqual("if (m.pc == 0x0200) goto" in text, there)
        good = file(*two)
        for bad in (good[:-1], good[:30], file((2, 0, [(0, code)])), file((0, 0, [(0xFF8, code)])), file((1, 0, []))):
            self.assertFalse("vu_programs0.cpp" in build_library.generate(elf, bad)[0])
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
            class Library(ctypes.Structure):
                _fields_ = [("abi", ctypes.c_uint32), ("state", ctypes.c_uint32), ("count", ctypes.c_uint32), ("pieces", ctypes.c_void_p), ("unit", ctypes.c_uint32), ("parts", ctypes.c_uint32)]
            get = ctypes.CDLL(lib).recomp_ps2_game
            get.restype = ctypes.POINTER(Library)
            self.assertEqual((get(2).contents.abi, get(2).contents.parts), (2, 1))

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
