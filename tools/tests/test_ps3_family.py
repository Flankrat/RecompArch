# SPDX-License-Identifier: GPL-3.0-or-later
"""The PlayStation 3 as the program sees it: the family's library, a program of our own (tools/ps3_test/programs/family.c)
with its code compiled by tools/ps3/build_game.py, both played by a made-up hub (tools/ps3_test/family_main.cpp).

On Linux and Windows; the program needs the PowerPC compiler test_ps3_system.py names."""
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "ps3"))
sys.path.insert(0, str(ROOT / "tools" / "tests"))
import build_game  # noqa: E402
import test_ps3_system as system  # noqa: E402

WINDOWS = os.name == "nt"
PROGRAM = "[info] [program] "


@unittest.skipUnless(system.CXX and (system.GCC and os.name == "posix" or system.gcc_in_wsl()), "needs powerpc64-linux-gnu-gcc (Windows: in WSL) and a C++ compiler")
class FamilyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.here = pathlib.Path(temp.name)
        shared = [] if WINDOWS else ["-fPIC", "-fvisibility=hidden", "-pthread"]
        sources = [s for s in system.SOURCES if s.name != "main.cpp"] + [ROOT / "runtime/ps3/ps3_family.cpp"]
        objects = []
        for s in sources:
            objects.append(str(cls.here / (s.stem + ".o")))
            subprocess.run([*system.CXX, *system.CXX_OPTIONS, *shared, "-c", "-o", objects[-1], str(s)], check=True)
        cls.library = str(cls.here / ("recomparch_ps3.dll" if WINDOWS else "recomparch_ps3.so"))
        subprocess.run([*system.CXX, "-shared", "-o", cls.library, *objects, *(["-luser32"] if WINDOWS else ["-pthread", "-ldl"])], check=True)
        cls.hub = str(cls.here / "hub.exe")
        subprocess.run([*system.CXX, *system.CXX_OPTIONS, "-o", cls.hub, str(ROOT / "tools/ps3_test/family_main.cpp"), *([] if WINDOWS else ["-pthread", "-ldl"])], check=True)
        cls.program = cls.here / "family.elf"
        system.build_program("family", cls.program)
        cls.code = cls.here / build_game.LIBRARY
        build_game.build(cls.program, cls.code)

    def setUp(self):
        self.saves = pathlib.Path(tempfile.mkdtemp(dir=self.here))

    def flag(self, name):
        (self.saves / "ps3" / "app_home").mkdir(parents=True, exist_ok=True)
        (self.saves / "ps3" / "app_home" / name).write_bytes(b"")

    def play(self, *options, program=None, code=None):
        r = subprocess.run([self.hub, self.library, str(program or self.program), str(code or self.code), str(self.saves), *options], capture_output=True, timeout=300)
        return r.returncode, r.stdout.decode().splitlines()

    def said(self, lines):
        return [line[len(PROGRAM):] for line in lines if line.startswith(PROGRAM)]

    def test_plays_pauses_saves_and_leaves(self):
        # the lower button of the host's pad is the cross, the right one the circle, which makes it shake
        status, lines = self.play("--pads=1:0x1000;0x2000", "--pause=3", "--seconds=6")
        text = "\n".join(lines)
        self.assertEqual(status, 0, text)
        self.assertEqual(self.said(lines), ["/app_home/program.self", "played before 0", "buttons 00000040", "buttons 00000000", "buttons 00000020", "buttons 00000000",
                                            "save 00000000", "asked to leave"], text)
        for line in ("paused: stood still", "resumed: goes on", "rumble 51400 65535", "[info] the program ended itself (5)", "[info] instructions interpreted: 0", "stop: 0"):
            self.assertIn(line, lines)
        m = re.search(r"pictures: (\d+), last 1280 x 720 FF1020C0, red (\d+)", text)
        self.assertTrue(m, text)
        self.assertGreater(int(m.group(2)), 0, text)
        self.assertGreater(int(m.group(1)), int(m.group(2)) + 10, text)
        blocks, left, right, changes = re.search(r"sound: (\d+) blocks, loudest (\S+) (\S+), (\d+) changes", text).groups()
        self.assertEqual((left, right), ("0.50", "0.25"))
        self.assertGreater(int(blocks), 50)
        self.assertGreater(int(changes), int(blocks) * 4, text)  # 1,000 a second in 187.5 blocks a second, less what was silent
        # the save is there, in the player's folder, and the next time it is read
        self.assertEqual((self.saves / "ps3" / "dev_hdd0" / "game" / "FAMILY001" / "save").read_bytes(), b"\0\0\0\1")
        self.assertEqual(self.said(self.play("--seconds=1")[1])[1], "played before 1")

    def test_every_button_and_direction(self):
        # what the host's pad has, and what the console's says: buttons by where they lie
        buttons = {0x0001: 0x1000, 0x0002: 0x4000, 0x0004: 0x8000, 0x0008: 0x2000, 0x0010: 0x0800, 0x0020: 0x0100, 0x0040: 0x0200, 0x0080: 0x0400,
                   0x0100: 0x0004, 0x0200: 0x0008, 0x1000: 0x0040, 0x2000: 0x0020, 0x4000: 0x0080, 0x8000: 0x0010}
        pads, want = [], []
        for host, console in buttons.items():
            pads.append(hex(host))
            want += [f"buttons {console:08X}", "buttons 00000000"]
        # the sticks as the console has them: right x, right y, left x, left y; 0 is left and up
        for pad, sticks in (("0,-32768", "80800080"), ("0,32767", "8080FF80"), ("0,0,32767", "80808000"), ("0,0,-32768", "808080FF"),
                            ("0,0,0,-32768", "00808080"), ("0,0,0,32767", "FF808080"), ("0,0,0,0,32767", "80008080"), ("0,0,0,0,-32768", "80FF8080")):
            pads.append(pad)
            want += [f"sticks {sticks}", "sticks 80808080"]
        for pad, console in (("0,0,0,0,0,255", 1), ("0,0,0,0,0,0,255", 2)):
            pads.append(pad)
            want += [f"buttons {console:08X}", "buttons 00000000"]
        status, lines = self.play("--pads=1:" + ";".join(pads), "--seconds=1")
        self.assertEqual(status, 0, lines)
        self.assertEqual([line for line in self.said(lines) if line.startswith(("buttons", "sticks"))], want)

    def test_interpreted_it_is_the_same_game(self):
        self.flag("ends")
        status, lines = self.play()
        other_status, other = self.play("--interpreted")
        self.assertEqual((status, other_status), (0, 0), lines + other)
        self.assertEqual(self.said(lines)[2:], ["save 00000000", "leaves by itself"])
        self.assertEqual(self.said(other)[2:], self.said(lines)[2:])
        self.assertIn("[info] instructions interpreted: 0", lines)
        self.assertNotIn("[info] instructions interpreted: 0", other)

    def test_one_that_never_listens_is_ended(self):
        self.flag("stubborn")
        for options in (("--seconds=1",), ("--seconds=1", "--stop-paused")):
            status, lines = self.play(*options)
            self.assertEqual(status, 0, lines)
            self.assertIn("[info] the program was ended: it did not leave by itself", lines)
            self.assertNotIn("asked to leave", self.said(lines))

    def test_stopped_while_paused_it_still_saves(self):
        status, lines = self.play("--seconds=1", "--stop-paused")
        self.assertEqual(status, 0, lines)
        self.assertEqual(self.said(lines)[-1], "asked to leave")

    def test_stopped_before_it_began(self):
        status, lines = self.play("--stop-early")
        self.assertEqual(status, 0, lines)
        self.assertEqual(lines, ["stop: 0", "pictures: 0, last 0 x 0 00000000, red 0", "sound: 0 blocks, loudest 0.00 0.00, 0 changes of sign"])

    def test_a_fault_is_told(self):
        self.flag("fault")
        status, lines = self.play()
        self.assertEqual(status, 0, lines)
        self.assertIn('[notice] The game stopped: The program used memory that isn\'t there: address 00000040, in thread "main".', lines)

    def test_what_does_not_fit_is_refused(self):
        def refused(**how):
            status, lines = self.play(**how)
            self.assertEqual(status, 1, lines)
            self.assertEqual(list((self.saves).iterdir()), [])
            return lines[-1]
        self.assertEqual(refused(code="-"), "not opened: the game's code hasn't been built")
        self.assertRegex(refused(code=self.here / "none.so"), r"^not opened: The game's code \(.*none\.so\) can't be loaded\. Build the game again\.$")
        other = self.here / "other.elf"
        other.write_bytes(self.program.read_bytes() + b"\0")
        self.assertEqual(refused(program=other), "not opened: The game's code was built from another program file. Build the game again.")
        locked = self.here / "locked.self"
        locked.write_bytes(b"SCE\0" + bytes(1020))
        self.assertRegex(refused(program=locked), "^not opened: ")
        self.assertRegex(refused(program=self.here / "nothing.elf"), "^not opened: the program file can't be read: ")

    def test_code_of_another_version_is_refused(self):
        kit = self.here / "another"
        shutil.copytree(ROOT / "runtime/ps3/ppu", kit / "runtime/ps3/ppu")
        (kit / "runtime/cpu").mkdir(parents=True)
        shutil.copy(ROOT / "runtime/cpu/game_dll_stack_probe.h", kit / "runtime/cpu")
        header = kit / "runtime/ps3/ppu/ppu_library.h"
        text = header.read_text(encoding="utf-8")
        header.write_text(re.sub(r"(kPpuLibraryVersion = )\d+", r"\g<1>999", text), encoding="utf-8")
        ours, build_game.PPU = build_game.PPU, kit / "runtime/ps3/ppu"
        try:
            build_game.build(self.program, kit / build_game.LIBRARY)
        finally:
            build_game.PPU = ours
        status, lines = self.play(code=kit / build_game.LIBRARY)
        self.assertEqual((status, lines[-1]), (1, "not opened: The game's code was built for another version of RecompArch. Build the game again."))


if __name__ == "__main__":
    unittest.main()
