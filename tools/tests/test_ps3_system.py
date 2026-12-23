# SPDX-License-Identifier: GPL-3.0-or-later
"""PlayStation 3: whole programs on our version of the console's system (runtime/ps3/lv2): threads, waiting
for each other, memory, files, time, controllers, sound, pictures without 3D.

The programs in tools/ps3_test/programs are compiled for the console with a 64-bit PowerPC compiler
(Debian, Ubuntu: gcc-powerpc64-linux-gnu) and skipped without one. What they should print was worked out
from what each line means and stands in the .txt files."""
import math
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "ps3"))
sys.path.insert(0, str(ROOT / "tools" / "tests"))
import cxx_compiler  # noqa: E402
import ppu_translate  # noqa: E402
import ps3_drawings  # noqa: E402
import ps3_program  # noqa: E402

GCC = shutil.which("powerpc64-linux-gnu-gcc")
CXX = cxx_compiler.find_cxx()
PROGRAMS = ROOT / "tools" / "ps3_test" / "programs"
SOURCES = [ROOT / "tools/ps3_run/main.cpp", *sorted((ROOT / "runtime/ps3/lv2").glob("*.cpp")), *sorted((ROOT / "runtime/ps3/libs").glob("*.cpp")),
           *sorted((ROOT / "runtime/ps3/rsx").glob("*.cpp")), ROOT / "runtime/ps3/loader/ps3_file.cpp", ROOT / "runtime/ps3/loader/sfo.cpp",
           ROOT / "runtime/ps3/ppu/ppu_run.cpp", ROOT / "runtime/platform/linux/fiber.cpp"]


def build_program(name, to):
    subprocess.run([GCC, "-O2", "-Wall", "-Wextra", "-Werror", "-mcpu=cell", "-ffreestanding", "-fno-tree-loop-distribute-patterns", "-nostdlib", "-static",
                    "-fno-stack-protector", "-fno-pic", "-no-pie", "-T", str(PROGRAMS / "ps3.ld"), "-Wl,--build-id=none", "-o", str(to),
                    str(PROGRAMS / f"{name}.c")], check=True)


# A PARAM.SFO made here, independently of runtime/ps3/loader/sfo.cpp: header, entries, keys, values (little-endian)
DISC_SFO = {"APP_VER": "01.02", "ATTRIBUTE": 0, "CATEGORY": "DG", "PARENTAL_LEVEL": 3, "PS3_SYSTEM_VER": "03.4000", "RESOLUTION": 13,
            "SOUND_FORMAT": 1, "TITLE": "Made-up Disc", "TITLE_00": "Title in Japanese", "TITLE_01": "Made-up Disc (English)",
            "TITLE_ID": "TEST00001", "VERSION": "01.00"}


def make_sfo(values):
    keys, data, entries = b"", b"", b""
    for name in sorted(values):
        v = values[name]
        if isinstance(v, int):
            raw, form, length, room = struct.pack("<I", v), 0x0404, 4, 4
        else:
            raw = v.encode() + b"\0"
            form, length, room = 0x0204, len(raw), (len(raw) + 3) // 4 * 4 + 4
        entries += struct.pack("<HHIII", len(keys), form, length, room, len(data))
        keys += name.encode() + b"\0"
        data += raw.ljust(room, b"\0")
    key_at = 20 + len(entries)
    data_at = (key_at + len(keys) + 3) // 4 * 4
    return (b"\0PSF" + struct.pack("<IIII", 0x101, key_at, data_at, len(values)) + entries + keys).ljust(data_at, b"\0") + data


class CoverageTest(unittest.TestCase):
    def test_every_system_function_is_called_by_a_test_program(self):
        ours = "".join(p.read_text(encoding="utf-8") for d in ("lv2", "libs") for p in sorted((ROOT / "runtime/ps3" / d).glob("*.cpp")))
        programs = "".join(p.read_text(encoding="utf-8") for p in [*sorted(PROGRAMS.glob("*.c")), PROGRAMS / "commands.h"])
        shared = (PROGRAMS / "ps3.h").read_text(encoding="utf-8")
        numbers = {int(n) for n in re.findall(r"\bcall(?:_all)?\((\d+)", programs + shared)}
        have = {int(n) for n, _ in re.findall(r"\{ (\d+), (LV2_CALL\(|[A-Z])", ours)}
        self.assertGreater(len(have), 60)
        self.assertEqual(have - numbers, set())
        names = {(library, int(number, 16)): name for library, name, number in
                 re.findall(r"(?:WISH|FUNCTION)\((\w+), (\w+), (0x[0-9a-fA-F]+)", programs + shared)}
        functions = {(library, int(number, 16)) for library, number in re.findall(r'\{ "(\w+)", (0x[0-9A-F]+), ', ours)}
        self.assertGreater(len(functions), 90)
        self.assertEqual(functions - set(names), set())
        inside = programs + shared.split("// ---- printing")[1]
        for f in functions:
            self.assertRegex(inside, rf"\b{names[f]}\(", f"nobody calls {f}")


@unittest.skipUnless(GCC and CXX and os.name == "posix", "needs powerpc64-linux-gnu-gcc, a C++ compiler and Linux")
class SystemTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.folder = pathlib.Path(cls.temp.name)
        objects = []
        for s in SOURCES:  # once for all programs
            objects.append(cls.folder / (s.stem + ".o"))
            subprocess.run([*CXX, "-std=c++20", "-O1", "-ffp-contract=off", "-DPS3_TRANSLATED", "-c", "-o", str(objects[-1]), str(s)], check=True)
        for name in ("threads", "files", "stuck", "devices", "picture", "rest", "order", "wrong", "triangles", "list", "game"):
            elf = cls.folder / f"{name}.elf"
            build_program(name, elf)
            _, files = ppu_translate.translate(ps3_program.read_program(elf.read_bytes()), cls.folder / name)
            subprocess.run([*CXX, "-std=c++20", "-O1", "-ffp-contract=off", f"-I{ROOT / 'runtime/ps3/ppu'}", "-o", str(cls.folder / f"{name}.run"),
                            *map(str, files), *map(str, objects)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_program(self, name, *options, arguments=()):
        r = subprocess.run([str(self.folder / f"{name}.run"), str(self.folder / f"{name}.elf"), *options, "--", *arguments], capture_output=True, timeout=120)
        last = r.stderr.decode().strip().splitlines()[-1]
        m = re.fullmatch(r"ended (\S+) code (-?\d+) hash (\w+) guest (\S+) interpreted (\d+)", last)
        self.assertTrue(m, r.stderr)
        return r.stdout.decode(), m.group(1), int(m.group(2)), m.group(3), int(m.group(5))

    def test_threads(self):
        want = (PROGRAMS / "threads.txt").read_text()
        text, end, code, first, interpreted = self.run_program("threads", arguments=("one", "two"))
        self.assertEqual((text, end, code, interpreted), (want, "exited", 7, 0))
        # the same again; and interpreted: the very same turns, because guest time is the same
        self.assertEqual(self.run_program("threads", arguments=("one", "two"))[3], first)
        text, _, _, same, interpreted = self.run_program("threads", "--interpret", arguments=("one", "two"))
        self.assertEqual((text, same), (want, first))
        self.assertGreater(interpreted, 100000)
        # other turns, the same result
        others = set()
        for seed in range(1, 25):
            text, end, code, other, _ = self.run_program("threads", "--seed", str(seed), arguments=("one", "two"))
            self.assertEqual((text, end, code), (want, "exited", 7), f"seed {seed}")
            others.add(other)
        self.assertGreater(len(others), 20)

    def test_files(self):
        with tempfile.TemporaryDirectory() as disk:
            for how in ((), ("--interpret",)):
                text, end, code, _, _ = self.run_program("files", "--folder", f"/dev_hdd0={disk}", *how)
                self.assertEqual((text, end, code), ((PROGRAMS / "files.txt").read_text(), "exited", 0))
                self.assertEqual(list(pathlib.Path(disk).iterdir()), [])

    def test_devices(self):
        script = self.folder / "pads.txt"
        # (pressed a little after a millisecond, so that no rounding decides who saw it)
        script.write_text("0 0\n20.3 4000\n30.3 4080 0 255 128 7\n40.3 0 128 128 128 128 exit\n")
        for how in ((), ("--interpret",), ("--seed", "3")):
            sound = self.folder / "sound.raw"
            text, end, code, _, _ = self.run_program("devices", "--pads", str(script), "--sound", str(sound), *how)
            self.assertEqual((text, end, code), ((PROGRAMS / "devices.txt").read_text(), "exited", 0), how)
            v = struct.unpack(f"<{sound.stat().st_size // 4}f", sound.read_bytes())
            self.assertGreaterEqual(len(v), 42 * 512)
            # the program counts samples; the first block it could fill is played after the silent ones
            start = next(k for k in range(0, len(v), 2) if v[k])
            self.assertEqual(start % 512, 2, "whole blocks (the first sample is 0)")
            for k in range(0, 40 * 512 - 2, 2):
                n = k // 2 + 1
                self.assertEqual(v[start + k:start + k + 2], ((n % 1000) / 1024, -(n % 1000) / 1024), f"sample {n}")

    def expected_picture(self, n):
        """What picture.c says, done a second time in another way: a function of the place."""
        def small(x, y):  # 5, 6 and 5 bits, widened
            r, g, b = x * 2, y * 4, 7
            return r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2
        rows = []
        for y in range(720):
            row = [(0x10, 0x20, 0x30 + n)] * 1280
            if 50 <= y < 150:
                row[100:300] = [(0xC0, 0, 0)] * 200
            if 100 <= y < 200:
                row[200:400] = [(0x55, *p[1:]) for p in row[200:400]]
            if 300 <= y < 364:
                row[400:464] = [(x * 4, (y - 300) * 4, x ^ (y - 300)) for x in range(64)]
            if 300 <= y < 492:
                # (a third isn't a whole number of 2 ** 20ths: the place is rounded down as the hardware's step does)
                step = (1 << 20) // 3
                v = (y - 300) * step >> 20
                row[600:792] = [(u * 4, v * 4, u ^ v) for u in (x * step >> 20 for x in range(192))]
            if 300 <= y < 332:
                row[900:920] = [small(x // 2, (y - 300) // 2) for x in range(20)]
            if y == 10:
                row[4:12] = [(0, 0, k) for k in range(1, 9)]
            rows.append(b"".join(map(bytes, row)))
        return b"P6\n1280 720\n255\n" + b"".join(rows)

    def test_pictures(self):
        want = [self.expected_picture(n) for n in range(4)]
        for how in ((), ("--interpret",), ("--seed", "5")):
            with tempfile.TemporaryDirectory() as t:
                text, end, code, _, _ = self.run_program("picture", "--pictures", t, *how)
                self.assertEqual((text, end, code), ((PROGRAMS / "picture.txt").read_text(), "exited", 0), how)
                self.assertEqual(len(list(pathlib.Path(t).iterdir())), 4)
                for n in range(4):
                    self.assertTrue((pathlib.Path(t) / f"{n}.ppm").read_bytes() == want[n], f"picture {n} {how}")

    # triangles.c, worked out from what each picture is meant to be, not from how it is drawn
    @staticmethod
    def texel(x, y):
        x, y = min(max(x, 0), 15), min(max(y, 0), 15)
        return x * 17, y * 17, (x ^ y) * 17

    FIELDS = dict(enumerate((  # small fields, one for each thing that can be set (see fields() in triangles.c); None: worked out below
        (133, 61, 92), (51, 255, 153), (0, 255, 0), (255, 255, 0), (255, 0, 255), (0, 255, 255), (255, 255, 255), (102, 102, 102),
        (0, 66, 255), (170, 0, 85), (0, 255, 0), (255, 102, 0), None, (153, 153, 153), (51, 102, 102), (153, 204, 255), (102, 0, 153), (0, 102, 0),
        None, (0, 255, 0), (0, 255, 0), (255, 255, 0), (0, 255, 0), (0, 255, 0), (0, 255, 0), (0, 102, 51), (255, 255, 255), (153, 255, 51),
        (0, 255, 0), (255, 0, 0), None, (64, 64, 64), (255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 0, 0), (255, 255, 255), (255, 255, 255),
        (255, 255, 255), (255, 255, 255), (0, 0, 0), (255, 255, 255), (51, 102, 153), None, (0, 255, 0), (64, 64, 64), (255, 0, 0), (132, 132, 132),
        (255, 0, 255), (255, 0, 255), (153, 51, 0), (153, 51, 0))))

    def expected_triangles(self, n, x, y):
        """The colour of a pixel, and how far off each part may be."""
        px, py = x + 0.5, y + 0.5
        if n == 0:
            if 40 <= x < 200 and 30 <= y < 110:
                return (255, 128, 64), 0
            if 150 <= x < 300 and 130 <= y < 230:
                return (102, 102, 102), 0
            if 220 <= x < 260 and 20 <= y < 60 and px - 220 < py - 20:  # (on the slope itself: not ours to say)
                return (0, 0, 255), 0
            if px - 220 == py - 20 and 20 <= y < 60:
                return None, 0
            if 20 <= x < 120 and 120 <= y < 220 and px - 20 <= py - 120:
                if px - 20 == py - 120:
                    return None, 0
                blue = (px - 20) / 100
                red = 1 - (py - 120) / 100
                return tuple(255 * v for v in (red, 1 - red - blue, blue)), 1
        elif n == 1:
            if 10 <= x < 26 and 10 <= y < 26:
                return self.texel(x - 10, y - 10), 0
            if 40 <= x < 72 and 10 <= y < 42:
                return self.texel((x - 40) // 2, (y - 10) // 2), 0
            if 100 <= x < 228 and 50 <= y < 178:
                u, v = (px - 100) / 8 - 0.5, (py - 50) / 8 - 0.5
                a, b = math.floor(u), math.floor(v)
                corners = [[self.texel(a + i, b + j) for i in (0, 1)] for j in (0, 1)]
                u, v = u - a, v - b
                return tuple((corners[0][0][k] * (1 - u) + corners[0][1][k] * u) * (1 - v) + (corners[1][0][k] * (1 - u) + corners[1][1][k] * u) * v
                             for k in range(3)), 1
        elif n == 2:
            first, second = 40 <= x < 280 and 40 <= y < 160, 40 <= x < 280 and 80 <= y < 200
            if first and (not second or px < 160):  # nearer on the left half
                return (255, 64, 0), 0
            if second:
                return (0, 255, 128), 0
        elif n == 4:
            # small fields, one for each thing that can be set (see fields() in triangles.c)
            number, inside = (x - 10) // 30 + (y - 10) // 30 * 10, (x - 10) % 30 < 20 and (y - 10) % 30 < 20
            if not 10 <= x < 310 or y < 10 or not inside or number not in self.FIELDS:
                return (0, 0, 0), 0
            u, v = (x - 10) % 30, (y - 10) % 30
            if number == 3 and u >= 10 or number in (6, 36, 37) and 8 <= u < 12 or number == 38 and u >= 8 or number == 10 and max(u, v) >= 8:
                return (0, 0, 0), 0
            if number == 12:  # as in a mirror, from two pixels before the picture to two behind it
                u, v = (-1 - k if k < 0 else 31 - k if k > 15 else k for k in (u - 2, v - 2))
                return self.texel(u, v), 0
            if number == 43:
                return self.texel(u, v), 0
            if number == 18:
                return ((0, 255, 0) if u < 6 else (255, 0, 0)), 0
            if number == 30:
                return ((0, 255, 0) if (v < 10) == (u >= 10) else (0, 0, 0)), 0
            return self.FIELDS[number], 0
        else:
            # the floor: at height t the distance is 1 + t, and the place on the screen (220 + (40 - 220) t) / (1 + t)
            t = (220 - py) / (py + 180)
            s = (px * (1 + t) - 20 - 140 * t) / 280
            edges = [s, 1 - s, t, 1 - t]
            if min(abs(e) for e in edges) < 1e-3 or min(edges) > 0 and (abs(s - t) < 4e-3 or abs(t - 0.25) < 4e-3 or abs(s * 8 % 1 - round(s * 8 % 1)) < 3e-2):
                return None, 0  # an edge runs through here
            if min(edges) > 0 and not (s * 4 % 1 > 0.5 and t < 0.25):
                red, green = (s * s, 0.5) if s > t else (math.sqrt(t), math.cos(s))
                return tuple(255 * v for v in (red, green, (0.6 * t + 0.4) / math.sqrt(s * s + t * t + 0.25))), 1
        return (0, 0, 0), 0

    def test_triangles(self):
        first = None
        for how in ((), ("--interpret",), ("--seed", "3")):
            with tempfile.TemporaryDirectory() as t:
                text, end, code, _, _ = self.run_program("triangles", "--pictures", t, *how)
                self.assertEqual((text, end, code), ((PROGRAMS / "triangles.txt").read_text(), "exited", 0), how)
                pictures = [(pathlib.Path(t) / f"{n}.ppm").read_bytes() for n in range(5)]
            if first:
                self.assertTrue(pictures == first, how)
                continue
            first = pictures
            for n, picture in enumerate(pictures):
                self.assertTrue(picture.startswith(b"P6\n320 240\n255\n"))
                pixels, left_out = picture[-320 * 240 * 3:], 0
                for y in range(240):
                    for x in range(320):
                        want, off = self.expected_triangles(n, x, y)
                        got = tuple(pixels[(y * 320 + x) * 3:][:3])
                        if want is None:
                            left_out += 1
                        elif max(abs(a - b) for a, b in zip(got, want)) > off + (0.51 if off else 0):
                            self.fail(f"picture {n}, {x} {y}: {got}, not {want}")
                self.assertLess(left_out, (141, 1, 1, 4000, 1)[n])

    def test_table_of_drawings(self):
        # every operation of both kinds of small programs, tests, mixing, textures, corners: ps3_drawings.py
        for how in ((), ("--interpret",)):
            with tempfile.TemporaryDirectory() as t:
                wrong, said, cases = ps3_drawings.run([self.folder / "list.run", self.folder / "list.elf", *how], t)
                self.assertEqual(wrong, [], said)
                self.assertGreater(cases, 2600)

    def test_a_drawing_that_takes_too_much_work(self):
        # with room for 2,500 instructions and the like, the first box (3,200 squares of 2 x 2 pixels, each looked at and run through one instruction) stops in the middle,
        # the smaller triangle beside it is drawn in full: each drawing has room of its own
        with tempfile.TemporaryDirectory() as t:
            r = subprocess.run([str(self.folder / "triangles.run"), str(self.folder / "triangles.elf"), "--pictures", t, "--most-work", "2500"], capture_output=True, timeout=120)
            self.assertIn(b"a drawing that takes this much work", r.stderr)
            picture = (pathlib.Path(t) / "0.ppm").read_bytes()[-320 * 240 * 3:]
        box = [picture[(y * 320 + 100) * 3:][:3] for y in range(30, 110)]
        done = box.index(bytes(3))
        self.assertTrue(20 < done < 50 and box == [bytes((255, 128, 64))] * done + [bytes(3)] * (80 - done), done)
        self.assertEqual({picture[(y * 320 + 221) * 3:][:3] for y in range(23, 60)}, {bytes((0, 0, 255))})

    def test_a_game_and_its_data(self):
        # a disc's folder as a game has it: PS3_GAME/PARAM.SFO and a file of its own; game.txt says what must come
        for how in ((), ("--interpret",)):
            with tempfile.TemporaryDirectory() as t:
                disc, disk = pathlib.Path(t) / "disc", pathlib.Path(t) / "disk"
                (disc / "PS3_GAME" / "USRDIR").mkdir(parents=True)
                disk.mkdir()
                (disc / "PS3_GAME" / "PARAM.SFO").write_bytes(make_sfo(DISC_SFO))
                (disc / "PS3_GAME" / "USRDIR" / "data.txt").write_text("Made-up data on the disc.")
                r = subprocess.run([str(self.folder / "game.run"), str(self.folder / "game.elf"), "--game", str(disc), "--folder", f"/dev_hdd0={disk}", *how],
                                   capture_output=True, timeout=120)
                self.assertEqual(r.stdout.decode(), (PROGRAMS / "game.txt").read_text(), how)
                self.assertRegex(r.stderr.decode(), r"ended exited code 0 ")
                self.assertIn("the game reports a problem with its data (type 2, 100 KB more needed, folder TESTDATA1)", r.stderr.decode())
                self.assertFalse((disk / "game" / "TESTDATA1").exists())
        # a game on the console's disk: its folder is /dev_hdd0/game/<name>, its size is counted
        with tempfile.TemporaryDirectory() as t:
            game, disk = pathlib.Path(t) / "TESTHDD01", pathlib.Path(t) / "disk"
            (game / "USRDIR").mkdir(parents=True)
            disk.mkdir()
            (game / "PARAM.SFO").write_bytes(make_sfo({**DISC_SFO, "CATEGORY": "HG"}))
            (game / "USRDIR" / "big").write_bytes(bytes(5000))
            r = subprocess.run([str(self.folder / "game.run"), str(self.folder / "game.elf"), "--game", str(game) + "/", "--folder", f"/dev_hdd0={disk}",
                                "--", "hdd"], capture_output=True, timeout=120)
            text = r.stdout.decode()
            for line in ("boot info 00000000\ntype 2\nfolder [TESTHDD01]", "boot check 00000000\ntype 2", "size KB 6\n", "folder [TESTHDD01]\n",
                         "title id 00000000\nis [TEST00001]", "size 00000000\nKB 6\n", "content [/dev_hdd0/game/TESTHDD01]\nusrdir [/dev_hdd0/game/TESTHDD01/USRDIR]"):
                self.assertIn(line, text)
        # a damaged PARAM.SFO: the boot check refuses, and the log says why; a locked program isn't run
        with tempfile.TemporaryDirectory() as t:
            disc = pathlib.Path(t)
            (disc / "PS3_GAME" / "USRDIR").mkdir(parents=True)
            good = make_sfo(DISC_SFO)
            (disc / "PS3_GAME" / "PARAM.SFO").write_bytes(good[:len(good) - 40])
            r = subprocess.run([str(self.folder / "game.run"), str(self.folder / "game.elf"), "--game", str(disc), "--", "hdd"], capture_output=True, timeout=120)
            self.assertIn("boot check 8001002A", r.stdout.decode())
            self.assertIn("PARAM.SFO is damaged", r.stderr.decode())
            (disc / "PS3_GAME" / "USRDIR" / "EBOOT.BIN").write_bytes(b"SCE\0" + bytes(1020))
            r = subprocess.run([str(self.folder / "game.run"), "--game", str(disc)], capture_output=True, timeout=60)
            self.assertRegex(r.stderr.decode(), r"ended not-readable ")
            r = subprocess.run([str(self.folder / "game.run"), "--game", str(disc / "PS3_GAME" / "USRDIR")], capture_output=True, timeout=60)
            self.assertEqual(r.returncode, 2)

    def test_the_rest(self):
        script = self.folder / "still.txt"
        script.write_text("0 0\n")
        with tempfile.TemporaryDirectory() as disk:
            for how in ((), ("--interpret",), *(("--seed", str(k)) for k in range(1, 7))):
                text, end, code, _, _ = self.run_program("rest", "--pads", str(script), "--folder", f"/dev_hdd0={disk}", *how)
                self.assertEqual((text, end, code), ((PROGRAMS / "rest.txt").read_text(), "exited", 0), how)

    def test_woken_but_not_yet_running(self):
        want = (PROGRAMS / "order.txt").read_text()
        for how in ((), ("--interpret",), *(("--seed", str(k)) for k in range(1, 13))):
            self.assertEqual(self.run_program("order", *how)[:3], (want, "exited", 0), how)

    def test_numbers_that_cannot_be(self):
        with tempfile.TemporaryDirectory() as disk, tempfile.TemporaryDirectory() as pictures:
            for how in ((), ("--interpret",)):
                got = self.run_program("wrong", "--folder", f"/dev_hdd0={disk}", "--pictures", pictures, *how)
                self.assertEqual(got[:3], ((PROGRAMS / "wrong.txt").read_text(), "exited", 0), how)
                self.assertEqual((os.listdir(disk), os.listdir(pictures)), ([], []))

    def test_memory_that_is_not_there(self):
        for letter in "rwjd":
            for how in ((), ("--interpret",)):
                self.assertEqual(self.run_program("wrong", *how, arguments=(letter,))[:2], ("", "fault"), f"{letter} {how}")

    def test_programs_in_a_wrong_place(self):
        # the code's part made 4 GiB large, or moved to where the system hands out memory
        elf = (self.folder / "stuck.elf").read_bytes()
        table, count = struct.unpack_from(">Q", elf, 32)[0], struct.unpack_from(">H", elf, 56)[0]
        k = next(k for k in range(count) if struct.unpack_from(">I", elf, table + 56 * k)[0] == 1)
        for address, size in ((0, 1 << 32), (0x2FFF0000, 0x20000), (0x60000000, 0x10000)):
            bad = bytearray(elf)
            struct.pack_into(">QQ", bad, table + 56 * k + 16, address, address)
            struct.pack_into(">Q", bad, table + 56 * k + 40, size)
            for other in range(count):  # (nothing else in the way)
                if other != k and struct.unpack_from(">I", elf, table + 56 * other)[0] == 1:
                    struct.pack_into(">I", bad, table + 56 * other, 0)
            program = self.folder / "misplaced.elf"
            program.write_bytes(bad)
            r = subprocess.run([str(self.folder / "stuck.run"), str(program), "--interpret"], capture_output=True, timeout=60)
            self.assertIn(b"ended not-readable", r.stderr, hex(address))

    def test_bad_ends(self):
        self.assertEqual(self.run_program("stuck")[:2], ("now\n", "stuck"))
        self.assertEqual(self.run_program("stuck", arguments=("trap",))[1], "fault")


if __name__ == "__main__":
    unittest.main()
