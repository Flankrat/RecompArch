# SPDX-License-Identifier: GPL-3.0-or-later
"""The PlayStation 3 as the program sees it: the family's library, a program of our own (tools/ps3_test/programs/family.c)
with its code compiled by tools/ps3/build_game.py, both played by a made-up hub (tools/ps3_test/family_main.cpp).

On Linux and Windows; the program needs the PowerPC compiler test_ps3_system.py names."""
import collections
import concurrent.futures
import ctypes
import os
import pathlib
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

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
        temp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(temp.cleanup)
        cls.here = pathlib.Path(temp.name)
        shared = [] if WINDOWS else ["-fPIC", "-fvisibility=hidden", "-pthread"]
        sources = [s for s in system.SOURCES if s.name != "main.cpp"] + [ROOT / "runtime/ps3/ps3_family.cpp"]
        objects = []
        for s in sources:
            objects.append(str(cls.here / (s.stem + ".o")))
            subprocess.run([*system.CXX, *system.CXX_OPTIONS, *shared, "-DPS3_CHECKS", "-c", "-o", objects[-1], str(s)], check=True)
        cls.library = str(cls.here / ("recomparch_ps3.dll" if WINDOWS else "recomparch_ps3.so"))
        subprocess.run([*system.CXX, "-shared", "-o", cls.library, *objects, *(["-luser32"] if WINDOWS else ["-pthread", "-ldl"])], check=True)
        cls.hub = str(cls.here / "hub.exe")
        subprocess.run([*system.CXX, *system.CXX_OPTIONS, "-o", cls.hub, str(ROOT / "tools/ps3_test/family_main.cpp"), *([] if WINDOWS else ["-pthread", "-ldl"])], check=True)
        system.build_program("family", cls.here / "family.elf")
        cls.program = cls.here / "rom.bin"  # (as an installed game's file is called: the name says nothing)
        shutil.copy(cls.here / "family.elf", cls.program)
        cls.code = cls.here / build_game.LIBRARY
        build_game.build(cls.program, cls.code)

    def setUp(self):
        self.saves = pathlib.Path(tempfile.mkdtemp(dir=self.here))

    def flag(self, name):
        (self.saves / "ps3" / "app_home").mkdir(parents=True, exist_ok=True)
        (self.saves / "ps3" / "app_home" / name).write_bytes(b"")

    def play(self, *options, program=None, code=None, **environment):
        r = subprocess.run([self.hub, self.library, str(program or self.program), str(code or self.code), str(self.saves), *options], capture_output=True, timeout=300, env={**os.environ, **environment})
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

    # Saves (the rule for every console): whenever the program is stopped or the PC's is killed, the save that is there is whole, the old one or a
    # new one, and nothing else lies beside it after a stop. In all ways to write one; compiled and interpreted in turn.
    WAYS = ("anew", "inside", "deletes", "folder", "moves", "reads")
    OLD = 0xFFFFFFFF

    def saves_of(self, flag):
        """A folder of saves of its own, with an old save in it, for a program that behaves like that."""
        saves = pathlib.Path(tempfile.mkdtemp(dir=self.here))
        (saves / "ps3/app_home").mkdir(parents=True)
        (saves / "ps3/app_home" / flag).write_bytes(b"")
        folder = saves / "ps3/dev_hdd0/game/FAMILY001"
        folder.mkdir(parents=True)
        (folder / "big").write_bytes(self.OLD.to_bytes(4, "big") * 16384)
        return saves, folder

    def whole(self, folder):
        """The number of the save that is there: all of its 64 KiB have to be of the same one."""
        data = (folder / "big").read_bytes()
        self.assertEqual(len(data), 65536)
        self.assertEqual(data, data[:4] * 16384)
        return int.from_bytes(data[:4], "big")

    def command(self, saves, *options):
        return [self.hub, self.library, str(self.program), str(self.code), str(saves), *options]

    def many(self, one, count=24):
        """one(k, a random number from 0 to 1, options) that many times, some at once; the interpreter's turn is every other."""
        chance = random.Random(count)
        jobs = [(k, chance.random(), ["--interpreted"] if k & 1 else []) for k in range(count)]
        with concurrent.futures.ThreadPoolExecutor(6) as pool:
            return list(pool.map(lambda job: one(*job), jobs))

    def test_a_save_is_whole_whenever_it_is_stopped(self):
        for way in self.WAYS:
            def stop(k, when, options):
                saves, folder = self.saves_of("saver_" + way)
                r = subprocess.run(self.command(saves, f"--seconds={0.5 + 0.7 * when}", "--leave", *options), capture_output=True, timeout=300)
                number = self.whole(folder)  # (first: whatever Stop answers, this has to be right)
                self.assertEqual(r.returncode, 0, r.stdout.decode())
                names = {p.name for p in folder.iterdir()}
                self.assertIn(names, ({"big"}, {"big", "new"}) if way == "moves" else ({"big"},))
                return number
            with self.subTest(way):
                self.assertTrue(any(n != self.OLD for n in self.many(stop)), "not one new save")

    def test_a_save_is_whole_whenever_it_is_killed(self):
        for way in self.WAYS:
            def kill(k, when, options):
                saves, folder = self.saves_of("saver_" + way)
                with subprocess.Popen(self.command(saves, *options), stdout=subprocess.PIPE) as p:
                    for line in p.stdout:
                        if b"the first is written" in line:
                            break
                    time.sleep(0.3 * when)
                    p.kill()
                return self.whole(folder)
            with self.subTest(way):
                self.assertTrue(any(n != self.OLD for n in self.many(kill)), "not one new save")

    def test_a_file_that_stays_open(self):
        """It is put in its place every few seconds, and at the end: a kill costs a few seconds, a stop nothing."""
        def numbers(folder):
            data = (folder / "log").read_bytes()
            count = len(data) // 4
            self.assertEqual(data, b"".join(n.to_bytes(4, "big") for n in range(1, count + 1)))
            return count

        def run(k, when, options):
            saves, folder = self.saves_of("keeper")
            if k < 2:
                with subprocess.Popen(self.command(saves, *options), stdout=subprocess.PIPE) as p:
                    for line in p.stdout:
                        if b"it writes" in line:
                            break
                    for _ in range(600):
                        if (folder / "log").exists():
                            break
                        time.sleep(0.1)
                    p.kill()
                self.assertGreater(numbers(folder), 1000)
                return
            for _ in range(2):  # the second time it goes on in the file that is there
                before = numbers(folder) if (folder / "log").exists() else 0
                r = subprocess.run(self.command(saves, "--seconds=7", "--leave", *options), capture_output=True, timeout=300)
                self.assertEqual(r.returncode, 0, r.stdout.decode())
                data = (folder / "log").read_bytes()
                added = [int.from_bytes(data[k:k + 4], "big") for k in range(before * 4, len(data), 4)]
                self.assertEqual(added, list(range(1, len(added) + 1)))
                self.assertGreater(len(added), 1000)
                if before:
                    break
                (folder / "log").write_bytes(data)
        self.many(run, 4)

    def test_a_slow_save(self):
        """One that takes ten seconds: killed after seven the old save is there, whole; stopped in the middle the game finishes it first."""
        def run(k, when, options):
            saves, folder = self.saves_of(("slow_anew", "slow_deletes")[k // 2 % 2])
            if k < 4:
                with subprocess.Popen(self.command(saves, *options), stdout=subprocess.PIPE) as p:
                    for line in p.stdout:
                        if b"it still writes" in line:
                            break
                    p.kill()
                self.assertEqual(self.whole(folder), self.OLD)
                return
            for seconds in (1, 4, 16):  # (a full PC may not have begun it when it is stopped)
                r = subprocess.run(self.command(saves, f"--seconds={seconds}", "--leave", *options), capture_output=True, timeout=300)
                self.assertEqual(r.returncode, 0, r.stdout.decode())
                if b"it writes" in r.stdout:
                    break
                self.assertEqual(self.whole(folder), self.OLD)
            self.assertEqual(self.whole(folder), 1, r.stdout.decode())
        self.many(run, 8)

    def test_a_rest_in_the_middle_of_a_save(self):
        """The console's clock goes on, but the save isn't finished: the old one stays, for a kill, a crash and Stop."""
        def killed(way, options):
            saves, folder = self.saves_of("rests_" + way)
            with subprocess.Popen(self.command(saves, *options), stdout=subprocess.PIPE) as p:
                for line in p.stdout:
                    if b"it rested" in line:
                        break
                time.sleep(1 if way == "kept" else 0)  # (it sleeps for a long time now)
                p.kill()
            # (kept: the one before it, which was whole; full: as long as the old one and at rest for half a minute, so it counts as whole)
            self.assertEqual(self.whole(folder), 1 if way in ("kept", "full") else self.OLD)

        def stopped(way, options):
            for seconds in (3, 4.5):  # (a full PC may not have begun when it is stopped)
                saves, folder = self.saves_of("rests_" + way)
                r = subprocess.run(self.command(saves, f"--seconds={seconds}", "--leave", *options), capture_output=True, timeout=300)
                self.assertEqual(r.returncode, 0, r.stdout.decode())
                self.assertEqual(self.whole(folder), self.OLD, r.stdout.decode())
                self.assertEqual([p.name for p in folder.iterdir()], ["big"])
                if b"it writes" in r.stdout:
                    break
        jobs = [(killed, way) for way in ("opened", "slowly", "full", "half", "kept")] + [(stopped, way) for way in ("half", "deleted", "crash")]
        jobs = [(how, way, options) for options in ([], ["--interpreted"]) for how, way in jobs]
        with concurrent.futures.ThreadPoolExecutor(8) as pool:
            for how, way, done in [(how.__name__, way, pool.submit(how, way, options)) for how, way, options in jobs]:
                with self.subTest(how, way=way):
                    done.result()

    def test_a_new_file_that_is_not_finished(self):
        """Half a save doesn't get its name when the program is stopped."""
        def stop(k, when, options):
            saves, folder = self.saves_of("piece")
            r = subprocess.run(self.command(saves, f"--seconds={0.8 + when}", "--leave", *options), capture_output=True, timeout=300)
            self.assertIn(b"it writes", r.stdout)
            self.assertEqual([p.name for p in folder.iterdir()], ["big"])
        self.many(stop, 4)

    def test_a_save_that_cannot_be_written(self):
        """The new contents have no place: the old save stays, and the game goes on."""
        def blocked(k, when, options):
            saves, folder = self.saves_of("saver_" + ("anew", "inside", "deletes", "reads")[k])
            (folder / "big.recomparch-new").mkdir()
            r = subprocess.run(self.command(saves, "--seconds=1", "--leave", *options), capture_output=True, timeout=300)
            self.assertEqual((r.returncode, self.whole(folder)), (0, self.OLD), r.stdout.decode())
        self.many(blocked, 4)

    @unittest.skipIf(WINDOWS, "Linux can give a program a limit for its files, which is like a full disk")
    def test_a_full_disk(self):
        import resource
        import signal

        def full():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            resource.setrlimit(resource.RLIMIT_FSIZE, (40000, 40000))

        def run(k, when, options):
            saves, folder = self.saves_of("saver_" + self.WAYS[k % 6])
            r = subprocess.run(self.command(saves, f"--seconds={0.5 + when}", "--leave", *options), capture_output=True, timeout=300, preexec_fn=full)
            self.assertEqual(r.returncode, 0, r.stdout.decode())
            if self.WAYS[k % 6] != "moves":  # (that one doesn't look whether its new file was written before it takes it)
                self.assertEqual(self.whole(folder), self.OLD)
        self.many(run, 12)

    @unittest.skipUnless(WINDOWS, "only Windows keeps a file that somebody reads from being replaced")
    def test_a_save_that_another_program_holds(self):
        def hold(k, when, options):  # stopped in the middle of a save, or between two: the last whole one waits for the next start
            saves, folder = self.saves_of("saver_" + self.WAYS[k // 2 % 6])
            with open(folder / "big", "rb"):
                r = subprocess.run(self.command(saves, f"--seconds={1.2 + 0.6 * when}", "--leave", *options), capture_output=True, timeout=300)
            self.assertEqual((r.returncode, self.whole(folder)), (0, self.OLD), r.stdout.decode())
            self.assertIn(b"[notice] The last save couldn't be put in its place", r.stdout)
            next((saves / "ps3/app_home").iterdir()).unlink()
            r = subprocess.run(self.command(saves, "--seconds=1"), capture_output=True, timeout=300)
            self.assertNotEqual(self.whole(folder), self.OLD, r.stdout.decode())
            self.assertEqual({p.name for p in folder.iterdir()} - {"save", "new"}, {"big"})
        self.many(hold, 24)

    def test_one_that_hangs_is_ended(self):
        def run(k, when, options):
            saves, _ = self.saves_of(("hangs", "hangs", "hangs_in_handler", "hangs_in_handler")[k])
            begun = time.monotonic()
            r = subprocess.run(self.command(saves, "--seconds=1", *options), capture_output=True, timeout=300)
            self.assertEqual(r.returncode, 0, r.stdout.decode())
            self.assertIn(b"the program was ended", r.stdout)
            return time.monotonic() - begun
        self.many(run, 4)

    def test_a_game_that_is_a_folder(self):
        """As the hub installs it: the program finds its files, what it writes goes to the player's saves, and the installed folder stays as it was."""
        installed = self.saves / "installed" / "folder"
        for name, text in {"USRDIR/level.txt": "level one", "USRDIR/other.txt": "other", "USRDIR/data/deep.txt": "a long text", "disc.txt": "on the disc"}.items():
            (installed / name).parent.mkdir(parents=True, exist_ok=True)
            (installed / name).write_text(text)
        (installed / "USRDIR/more").mkdir()
        (installed / "PARAM.SFO").write_bytes(system.make_sfo({**system.DISC_SFO, "CATEGORY": "HG", "TITLE_ID": "TESTOWN01"}))
        system.build_program("own", self.here / "own.elf")  # (not at once in its place: on Windows a folder for WSL would stay beside it)
        shutil.copy(self.here / "own.elf", installed / "USRDIR/EBOOT.BIN")
        system.build_program("game", self.here / "game.elf")
        before = {p: p.read_bytes() if p.is_file() else None for p in installed.rglob("*")}
        status, lines = self.play(program=installed / "USRDIR/EBOOT.BIN", code="-")
        self.assertEqual(status, 0, lines)
        want = (system.PROGRAMS / "own.txt").read_text().splitlines()
        # (this one is no disc: there is no /dev_bdvd at all)
        self.assertEqual(self.said(lines)[:-6], want[:-6])
        self.assertEqual({p: p.read_bytes() if p.is_file() else None for p in installed.rglob("*")}, before)
        own = self.saves / "ps3/dev_hdd0/game/TESTOWN01/USRDIR"
        self.assertEqual({p.relative_to(own).as_posix(): p.read_text() for p in own.rglob("*") if p.is_file()},
                         {"level.txt": "LEvel one", "data/deep.txt": "anew", "data/own.txt": "own",
                          "other.txt.recomparch-del": ""})  # (the installed one, which it removed, is hidden)
        # the second time it finds what it wrote
        status, lines = self.play(program=installed / "USRDIR/EBOOT.BIN", code="-")
        self.assertEqual(self.said(lines)[1:3], [want[1].replace("level one", "LEvel one"), want[2]])
        # cellGame knows it too; and as a disc, with the same files in PS3_GAME
        shutil.copy(self.here / "game.elf", installed / "USRDIR/EBOOT.BIN")
        lines = self.said(self.play(program=installed / "USRDIR/EBOOT.BIN", code="-")[1])
        self.assertEqual(lines[lines.index("boot check 00000000") + 1:][:2], ["type 2", "size KB 1"][:1] + lines[lines.index("boot check 00000000") + 2:][:1])
        self.assertIn("folder [TESTOWN01]", lines)
        disc = self.saves / "installed" / "disc" / "folder" / "PS3_GAME"
        shutil.copytree(installed, disc)
        lines = self.said(self.play(program=disc / "USRDIR/EBOOT.BIN", code="-")[1])
        self.assertEqual(lines[lines.index("boot check 00000000") + 1], "type 1")
        self.assertIn("content [/dev_bdvd/PS3_GAME]", lines)

    def test_stopped_while_paused_it_still_saves(self):
        status, lines = self.play("--seconds=1", "--stop-paused")
        self.assertEqual(status, 0, lines)
        self.assertEqual(self.said(lines)[-1], "asked to leave")

    def test_stopped_before_it_began(self):
        status, lines = self.play("--stop-early")
        self.assertEqual(status, 0, lines)
        self.assertEqual(lines, ["stop: 0", "pictures: 0, last 0 x 0 00000000, red 0", "sound: 0 blocks, loudest 0.00 0.00, 0 changes of sign"])

    def test_stop_does_not_wait_for_the_graphics_card(self):
        """Putting the card away takes a minute here. Stop still says that the game is through, and the process may end there: its save is whole."""
        began = time.monotonic()
        status, lines = self.play("--seconds=1", "--leave", RECOMP_TEST_SLOW_GRAPHICS="60000")
        self.assertEqual(status, 0, lines)
        self.assertIn("stop: 0", lines)
        self.assertLess(time.monotonic() - began, 55, lines)
        self.assertEqual((self.saves / "ps3" / "dev_hdd0" / "game" / "FAMILY001" / "save").read_bytes(), b"\0\0\0\1")

    def test_a_fault_is_told(self):
        self.flag("fault")
        status, lines = self.play()
        self.assertEqual(status, 0, lines)
        self.assertIn('[notice] The game stopped: The program used memory that isn\'t there: address 00000040, in thread "main".', lines)

    def test_a_question_is_told(self):
        """What the console would ask the player, and which answer was taken, stands over the game."""
        system.build_program("more", self.here / "more.elf")
        lines = self.play("--seconds=20", program=self.here / "more.elf")[1]
        for start, answer in (('[notice] The game asked a question: "Really?" ', " yes."), ('[notice] The game asked a question: "Really delete?" ', " no.")):
            self.assertTrue(any(line.startswith(start) and line.endswith(answer) for line in lines), lines)

    def test_what_does_not_fit_is_refused(self):
        def refused(**how):
            status, lines = self.play(**how)
            self.assertEqual(status, 1, lines)
            self.assertEqual(list((self.saves).iterdir()), [])
            return lines[-1]
        locked = self.here / "locked.self"
        locked.write_bytes(b"SCE\0" + bytes(1020))
        self.assertRegex(refused(program=locked), "^not opened: ")
        self.assertRegex(refused(program=self.here / "nothing.elf"), "^not opened: the program file can't be read: ")

    def interpreted_instead(self, **how):
        self.flag("ends")
        status, lines = self.play(**how)
        self.assertEqual(status, 0, lines)
        self.assertEqual(self.said(lines)[2:], ["save 00000000", "leaves by itself"])
        self.assertNotIn("[info] instructions interpreted: 0", lines)
        said = [line for line in lines if line.startswith("[notice] ")]
        self.assertEqual(len(said), 1, lines)
        self.assertTrue(said[0].startswith("[notice] The game runs slowly: "), said)
        return said[0].split(": ", 1)[1]

    def test_without_fitting_code_it_is_interpreted(self):
        self.assertEqual(self.interpreted_instead(code="-"), "The game's code hasn't been built. Build the game.")
        self.assertRegex(self.interpreted_instead(code=self.here / "none.so"), r"^The game's code \(.*none\.so\) can't be loaded\. Build the game again\.$")
        other = self.here / "other.elf"
        other.write_bytes(self.program.read_bytes() + b"\0")
        self.assertEqual(self.interpreted_instead(program=other), "The game's code was built from another program file. Build the game again.")

    def test_the_hubs_build_step(self):
        """tools/library_cores/core_ps3.py, as tools/build_rom_code.py calls it: the library plays, and carries the stamp."""
        sys.path.insert(0, str(ROOT / "tools" / "library_cores"))
        import core_ps3
        for name in core_ps3.CORE["files"]:
            self.assertTrue((ROOT / name).is_file(), name)
        steps = []
        Job = collections.namedtuple("Job", "rom out work missed llvm target jobs progress stamp")
        here = self.saves / "built"
        code = here / build_game.LIBRARY

        def job(rom):
            return Job(str(rom), str(code), str(here / "work"), None, None, "windows" if WINDOWS else "linux", 4, lambda *a: steps.append(a), "ps3 0123456789abcdef")
        self.assertIsNone(core_ps3.CORE["build"](job(self.program)))
        self.assertEqual(steps[0][:3], (1, 0, 0))
        self.assertEqual(steps[-1][0], 2)
        self.assertEqual(steps[-1][1], steps[-1][2])
        library = ctypes.CDLL(str(code))
        self.assertEqual(ctypes.string_at(ctypes.addressof(ctypes.c_char.in_dll(library, "recomp_rom_stamp"))), b"ps3 0123456789abcdef")
        if WINDOWS:  # (else the folder can't be removed)
            free = ctypes.windll.kernel32.FreeLibrary
            free.argtypes = [ctypes.c_void_p]
            free(library._handle)
        self.flag("ends")
        status, lines = self.play(code=code)
        self.assertEqual(status, 0, lines)
        self.assertIn("[info] instructions interpreted: 0", lines)
        locked = here / "locked.self"
        locked.write_bytes(b"SCE\0" + bytes(1020))
        self.assertRegex(core_ps3.CORE["build"](job(locked)), "^[A-Z].*\\.$")

    def test_what_ran_interpreted_is_in_the_next_build(self):
        def build(out, missed=None):  # as if nothing but the program's start had been found
            read = build_game.ps3_program.read_program
            translate = build_game.ppu_translate.translate

            def only_the_start(data):
                p = read(data)
                p.functions.clear()
                return p
            with mock.patch.object(build_game.ps3_program, "read_program", only_the_start), \
                    mock.patch.object(build_game.ppu_translate, "translate", lambda *a, **k: translate(*a, **{**k, "gaps": False})):
                build_game.build(self.program, out, missed=missed)
        self.flag("ends")
        little, more = (self.saves / name / build_game.LIBRARY for name in ("little", "more"))
        build(little)
        status, lines = self.play(code=little)
        self.assertEqual(status, 0, lines)
        self.assertNotIn("[info] instructions interpreted: 0", lines)
        said = [line for line in lines if "places ran that weren't compiled" in line]
        self.assertEqual(len(said), 1, lines)
        missed = self.saves / "missed_code.txt"
        found = missed.read_text().split()
        self.assertEqual(found, sorted(set(found)))
        self.assertIn(f"[info] {len(found)} places", said[0])
        # the same again finds nothing new and leaves the list alone; one more in it stays there
        missed.write_text("00000004\n" + "".join(f"{w}\n" for w in found) + "no address\n")
        before = missed.read_bytes()
        status, lines = self.play(code=little)
        self.assertFalse([line for line in lines if "places ran" in line], lines)
        self.assertEqual(missed.read_bytes(), before)
        build(more, missed)
        status, lines = self.play(code=more)
        self.assertEqual(status, 0, lines)
        self.assertIn("[info] instructions interpreted: 0", lines)

    def test_built_as_the_hub_builds_it(self):
        """tools/build_rom_code.py finds the console by itself (tools/library_cores) and builds its games."""
        out = self.saves / "code" / build_game.LIBRARY
        r = subprocess.run([sys.executable, str(ROOT / "tools/build_rom_code.py"), "--core", "core_ps3", "--rom", str(self.program), "--out", str(out),
                            "--progress", str(self.saves / "progress"), "--status", str(self.saves / "status"), "--jobs", "4"], capture_output=True, text=True, timeout=600)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertRegex((self.saves / "status").read_text(), "^ok ")
        sys.path.insert(0, str(ROOT / "tools"))
        import build_rom_code
        self.assertIn(build_rom_code.stamp("core_ps3").encode(), out.read_bytes())
        self.flag("ends")
        status, lines = self.play(code=out)
        self.assertEqual(status, 0, lines)
        self.assertIn("[info] instructions interpreted: 0", lines)

    def test_code_of_another_version_is_not_used(self):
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
        self.assertEqual(self.interpreted_instead(code=kit / build_game.LIBRARY), "The game's code was built for another version of RecompArch. Build the game again.")


if __name__ == "__main__":
    unittest.main()
