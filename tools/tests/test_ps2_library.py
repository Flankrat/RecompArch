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
            self.assertEqual((abi, pieces), (1, 1))
            self.assertGreater(state, 512)  # (32 registers of 16 bytes at least)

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
