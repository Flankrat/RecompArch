# SPDX-License-Identifier: GPL-3.0-or-later
"""PlayStation 3: whole programs on our version of the console's system (runtime/ps3/lv2): threads, waiting
for each other, memory, files, time, controllers, sound, pictures without 3D.

The programs in tools/ps3_test/programs are compiled for the console with a 64-bit PowerPC compiler
(Debian, Ubuntu: gcc-powerpc64-linux-gnu; on Windows the one inside WSL) and skipped without one. What they
should print was worked out from what each line means and stands in the .txt files. Most need Linux; the game's
(GameTest) runs on Windows too, and FoldersTest needs no such compiler: its programs are made here from
instruction words."""
import atexit
import functools
import math
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "ps3"))
sys.path.insert(0, str(ROOT / "tools" / "tests"))
import cxx_compiler  # noqa: E402
import ppu_translate  # noqa: E402
import ps3_drawings  # noqa: E402
import ps3_program  # noqa: E402
from test_ps3_translate import CODE, DATA, make_elf  # noqa: E402

GCC = shutil.which("powerpc64-linux-gnu-gcc")
CXX = cxx_compiler.find_cxx()
PROGRAMS = ROOT / "tools" / "ps3_test" / "programs"
SOURCES = [ROOT / "tools/ps3_run/main.cpp", *sorted((ROOT / "runtime/ps3/lv2").glob("*.cpp")), *sorted((ROOT / "runtime/ps3/libs").glob("*.cpp")),
           *sorted((ROOT / "runtime/ps3/rsx").glob("*.cpp")), ROOT / "runtime/ps3/loader/ps3_file.cpp", ROOT / "runtime/ps3/loader/sfo.cpp",
           ROOT / "runtime/ps3/loader/picture_file.cpp", ROOT / "runtime/ps3/ppu/ppu_run.cpp",
           *([ROOT / "runtime/platform/win32/fiber.cpp", ROOT / "runtime/platform/win32/stack_reserve.cpp"] if os.name == "nt"
             else [ROOT / "runtime/platform/linux/fiber.cpp"])]
CXX_OPTIONS = ["-std=c++20", "-O1", "-ffp-contract=off", *(["-DNOMINMAX", "-DWIN32_LEAN_AND_MEAN", "-D_CRT_SECURE_NO_WARNINGS"] if os.name == "nt" else [])]
RUN = ".exe" if os.name == "nt" else ".run"
s_built = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)  # ps3_run's object files, for all classes in here and in test_ps3_more.py
atexit.register(s_built.cleanup)  # (not at a module's end: the other module may come after it in the same run)


@functools.cache
def ps3_run_objects(translated):
    """ps3_run's own sources, compiled once: for a program's translated code, or to interpret any program."""
    folder = pathlib.Path(s_built.name) / ("translated" if translated else "interpreted")
    folder.mkdir()
    objects = []
    for s in SOURCES:
        objects.append(str(folder / (s.stem + ".o")))
        subprocess.run([*CXX, *CXX_OPTIONS, *(["-DPS3_TRANSLATED"] if translated else []), "-c", "-o", objects[-1], str(s)], check=True)
    return objects


@functools.cache
def gcc_in_wsl():
    """Windows: is the console's compiler there inside WSL?"""
    if os.name != "nt" or not shutil.which("wsl.exe"):
        return False
    try:
        return subprocess.run(["wsl.exe", "-e", "powerpc64-linux-gnu-gcc", "--version"], capture_output=True, timeout=60).returncode == 0
    except (OSError, subprocess.TimeoutExpired):
        return False


GCC_OPTIONS = ["-O2", "-Wall", "-Wextra", "-Werror", "-mcpu=cell", "-ffreestanding", "-fno-tree-loop-distribute-patterns", "-nostdlib", "-static",
               "-fno-stack-protector", "-fno-pic", "-no-pie", "-Wl,--build-id=none"]


def build_program(name, to):
    if os.name == "nt":
        # In a folder of its own with short names, so that no Windows path has to be told to Linux. It goes with the folder
        # the program is put into, not at once: WSL may hold it for a moment after its command has ended.
        work = pathlib.Path(tempfile.mkdtemp(prefix="wsl-", dir=pathlib.Path(to).parent))
        for p in PROGRAMS.glob("*.*"):
            shutil.copy(p, work)
        subprocess.run(["wsl.exe", "-e", "powerpc64-linux-gnu-gcc", *GCC_OPTIONS, "-T", "ps3.ld", "-o", "program.elf", f"{name}.c"], check=True, cwd=work)
        shutil.copy(work / "program.elf", to)
        return
    subprocess.run([GCC, *GCC_OPTIONS, "-T", str(PROGRAMS / "ps3.ld"), "-o", str(to), str(PROGRAMS / f"{name}.c")], check=True)


def build_translated(name, folder):
    """The program name.elf in folder, and name.run (Windows: name.exe): ps3_run with its translated code."""
    elf = folder / f"{name}.elf"
    build_program(name, elf)
    _, files = ppu_translate.translate(ps3_program.read_program(elf.read_bytes()), folder / name)
    subprocess.run([*CXX, *CXX_OPTIONS, f"-I{ROOT / 'runtime/ps3/ppu'}", "-o", str(folder / (name + RUN)), *map(str, files), *ps3_run_objects(True)], check=True)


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


def check_triangles(test, pictures, slack=0):
    """Every pixel of triangles.c's five pictures, but for those an edge runs through."""
    for n, picture in enumerate(pictures):
        test.assertTrue(picture.startswith(b"P6\n320 240\n255\n"))
        pixels, left_out = picture[-320 * 240 * 3:], 0
        for y in range(240):
            for x in range(320):
                want, off = SystemTest.expected_triangles(SystemTest, n, x, y)
                got = tuple(pixels[(y * 320 + x) * 3:][:3])
                if want is None:
                    left_out += 1
                elif max(abs(a - b) for a, b in zip(got, want)) > off + slack + (0.51 if off else 0):
                    test.fail(f"picture {n}, {x} {y}: {got}, not {want}")
        test.assertLess(left_out, (141, 1, 1, 4000, 1)[n])


@unittest.skipUnless(GCC and CXX and os.name == "posix", "needs powerpc64-linux-gnu-gcc, a C++ compiler and Linux")
class SystemTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.folder = pathlib.Path(cls.temp.name)
        for name in ("threads", "files", "stuck", "devices", "picture", "rest", "order", "wrong", "triangles", "list"):
            build_translated(name, cls.folder)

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
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as disk:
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
            with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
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
        (255, 0, 255), (255, 0, 255), (153, 51, 0), (153, 51, 0), (51, 153, 255))))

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
            with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
                text, end, code, _, _ = self.run_program("triangles", "--pictures", t, *how)
                self.assertEqual((text, end, code), ((PROGRAMS / "triangles.txt").read_text(), "exited", 0), how)
                pictures = [(pathlib.Path(t) / f"{n}.ppm").read_bytes() for n in range(5)]
            if first:
                self.assertTrue(pictures == first, how)
                continue
            first = pictures
            check_triangles(self, pictures)

    def test_table_of_drawings(self):
        # every operation of both kinds of small programs, tests, mixing, textures, corners: ps3_drawings.py
        for how in ((), ("--interpret",)):
            with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
                wrong, said, cases = ps3_drawings.run([self.folder / "list.run", self.folder / "list.elf", *how], t)
                self.assertEqual(wrong, [], said)
                self.assertGreater(cases, 2600)

    def test_a_drawing_that_takes_too_much_work(self):
        # with room for 2,500 instructions and the like, the first box (3,200 squares of 2 x 2 pixels, each looked at and run through one instruction) stops in the middle,
        # the smaller triangle beside it is drawn in full: each drawing has room of its own
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
            r = subprocess.run([str(self.folder / "triangles.run"), str(self.folder / "triangles.elf"), "--pictures", t, "--most-work", "2500"], capture_output=True, timeout=120)
            self.assertIn(b"a drawing that takes this much work", r.stderr)
            picture = (pathlib.Path(t) / "0.ppm").read_bytes()[-320 * 240 * 3:]
        box = [picture[(y * 320 + 100) * 3:][:3] for y in range(30, 110)]
        done = box.index(bytes(3))
        self.assertTrue(20 < done < 50 and box == [bytes((255, 128, 64))] * done + [bytes(3)] * (80 - done), done)
        self.assertEqual({picture[(y * 320 + 221) * 3:][:3] for y in range(23, 60)}, {bytes((0, 0, 255))})

    def test_the_rest(self):
        script = self.folder / "still.txt"
        script.write_text("0 0\n")
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as disk:
            for how in ((), ("--interpret",), *(("--seed", str(k)) for k in range(1, 7))):
                text, end, code, _, _ = self.run_program("rest", "--pads", str(script), "--folder", f"/dev_hdd0={disk}", *how)
                self.assertEqual((text, end, code), ((PROGRAMS / "rest.txt").read_text(), "exited", 0), how)

    def test_woken_but_not_yet_running(self):
        want = (PROGRAMS / "order.txt").read_text()
        for how in ((), ("--interpret",), *(("--seed", str(k)) for k in range(1, 13))):
            self.assertEqual(self.run_program("order", *how)[:3], (want, "exited", 0), how)

    def test_numbers_that_cannot_be(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as disk, tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as pictures:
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


@unittest.skipUnless(CXX and (GCC and os.name == "posix" or gcc_in_wsl()), "needs powerpc64-linux-gnu-gcc (Windows: in WSL) and a C++ compiler")
class GameTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.temp.cleanup)
        cls.folder = pathlib.Path(cls.temp.name)
        build_translated("game", cls.folder)
        cls.runner = str(cls.folder / ("game" + RUN))

    def test_files_on_every_system(self):
        """SystemTest's files.c, interpreted: Windows has rules of its own for files that are open or change their name."""
        build_program("files", self.folder / "files.elf")
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as disk:
            r = subprocess.run([self.runner, str(self.folder / "files.elf"), "--interpret", "--folder", f"/dev_hdd0={disk}"], capture_output=True, timeout=120)
            self.assertEqual(r.stdout.decode(), (PROGRAMS / "files.txt").read_text(), r.stderr.decode())
            self.assertEqual(os.listdir(disk), [])

    def test_a_folder_behind_another(self):
        build_program("own", self.folder / "own.elf")
        want = (PROGRAMS / "own.txt").read_text()
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
            game, disk = pathlib.Path(t) / "game", pathlib.Path(t) / "disk"
            files = {"USRDIR/level.txt": "level one", "USRDIR/other.txt": "other", "USRDIR/data/deep.txt": "a long text", "USRDIR/EBOOT.BIN": "", "PARAM.SFO": ""}
            for name, text in files.items():
                (game / name).parent.mkdir(parents=True, exist_ok=True)
                (game / name).write_text(text)
            (game / "USRDIR/more").mkdir()
            disc = pathlib.Path(t) / "disc"
            (disc / "PS3_GAME/USRDIR").mkdir(parents=True)
            (disc / "PS3_GAME/PARAM.SFO").write_bytes(make_sfo(DISC_SFO))
            (disc / "disc.txt").write_text("on the disc")
            (disk / "game/TESTOWN01/USRDIR").mkdir(parents=True)
            r = subprocess.run([self.runner, str(self.folder / "own.elf"), "--interpret", "--game", str(disc), "--folder", f"/dev_hdd0={disk}", "--behind", f"/dev_hdd0/game/TESTOWN01={game}",
                                "--behind", f"/app_home={game / 'USRDIR'}"], capture_output=True, timeout=120)
            self.assertEqual(r.stdout.decode().splitlines()[1:], want.splitlines()[1:], r.stderr.decode())
            self.assertEqual({p.relative_to(game).as_posix(): p.read_text() for p in game.rglob("*") if p.is_file()}, files)
            self.assertEqual({p.name for p in disc.iterdir()}, {"PS3_GAME", "disc.txt"})
            self.assertEqual((disc / "disc.txt").read_text(), "on the disc")

    def test_what_is_removed_stays_gone(self):
        """The program changes files of its installed folder, then removes and renames them. They are read-only there, as copied from a disc, and stay as they are."""
        build_program("gone", self.folder / "gone.elf")
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
            game, disk = pathlib.Path(t) / "game", pathlib.Path(t) / "disk"
            files = {"USRDIR/level.txt": "level one", "USRDIR/other.txt": "other", "USRDIR/data/deep.txt": "a long text", "USRDIR/data/extra.txt": "extra", "USRDIR/EBOOT.BIN": ""}
            for name, text in files.items():
                (game / name).parent.mkdir(parents=True, exist_ok=True)
                (game / name).write_text(text)
                (game / name).chmod(0o444)
            (disk / "game").mkdir(parents=True)
            said = ""
            for run in ((), ("--", "again")):
                r = subprocess.run([self.runner, str(self.folder / "gone.elf"), "--interpret", "--folder", f"/dev_hdd0={disk}", "--behind", f"/dev_hdd0/game/TESTOWN01={game}", *run],
                                   capture_output=True, timeout=120)
                self.assertRegex(r.stderr.decode(), r"ended exited code 0 ")
                said += r.stdout.decode()
            self.assertEqual(said.splitlines(), (PROGRAMS / "gone.txt").read_text().splitlines(), r.stderr.decode())
            self.assertEqual({p.relative_to(game).as_posix(): p.read_text() for p in game.rglob("*") if p.is_file()}, files)
            for name in files:
                (game / name).chmod(0o644)  # (or Windows couldn't delete them)

    @unittest.skipUnless(os.name == "posix", "with the folders before it such a name is too long for Windows")
    def test_the_longest_name_stays_gone(self):
        """A file whose name has 240 letters is changed and removed. In the next run it has to be gone still."""
        build_program("gone", self.folder / "gone_long.elf")
        with tempfile.TemporaryDirectory() as t:
            game, disk = pathlib.Path(t) / "game", pathlib.Path(t) / "disk"
            (game / "USRDIR").mkdir(parents=True)
            (game / "USRDIR" / ("n" * 240)).write_text("long")
            (disk / "game").mkdir(parents=True)
            for want in ("00000000", "80010006"):
                r = subprocess.run([self.runner, str(self.folder / "gone_long.elf"), "--interpret", "--folder", f"/dev_hdd0={disk}", "--behind", f"/dev_hdd0/game/TESTOWN01={game}",
                                    "--", "long"], capture_output=True, timeout=120)
                self.assertEqual(r.stdout.decode().splitlines(), [f"a long name, changed {want}", f"removed {want}"], r.stderr.decode())
            self.assertEqual((game / "USRDIR" / ("n" * 240)).read_text(), "long")

    def test_removed_to_be_written_anew(self):
        """The program removes an installed file it never changed and is ended while it writes the new one: the installed one is there again, not a
        piece of the new one. At once and after nine seconds; the PC's program killed, and stopped."""
        build_program("gone", self.folder / "gone_anew.elf")
        for way in ("b", "w"):
            for stopped in (False, True):
                with self.subTest(way=way, stopped=stopped), tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
                    game, disk = pathlib.Path(t) / "game", pathlib.Path(t) / "disk"
                    (game / "USRDIR").mkdir(parents=True)
                    (game / "USRDIR/other.txt").write_text("installed")
                    (disk / "game").mkdir(parents=True)
                    command = [self.runner, str(self.folder / "gone_anew.elf"), "--interpret", "--folder", f"/dev_hdd0={disk}", "--behind", f"/dev_hdd0/game/TESTOWN01={game}"]
                    begun = disk / "game/TESTOWN01/USRDIR/begun.txt"
                    if stopped:
                        r = subprocess.run([*command, "--until", "12", "--", way], capture_output=True, timeout=120)
                        self.assertTrue(begun.exists(), r.stderr.decode())
                    else:
                        with subprocess.Popen([*command, "--", way], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as p:
                            try:
                                while not begun.exists() and p.poll() is None:
                                    time.sleep(0.02)
                                self.assertIsNone(p.poll())
                            finally:
                                p.kill()
                    r = subprocess.run([*command, "--", "s"], capture_output=True, timeout=120)
                    self.assertEqual(r.stdout.decode(), "other.txt [installed]\n", r.stderr.decode())

    def test_a_game_and_its_data(self):
        # a disc's folder as a game has it: PS3_GAME/PARAM.SFO and a file of its own; game.txt says what must come
        for how in ((), ("--interpret",)):
            with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
                disc, disk = pathlib.Path(t) / "disc", pathlib.Path(t) / "disk"
                (disc / "PS3_GAME" / "USRDIR").mkdir(parents=True)
                other = disk / "game" / "OTHERGAME"  # another game on the disk: not for this one to delete
                (other / "USRDIR").mkdir(parents=True)
                (other / "PARAM.SFO").write_bytes(make_sfo({**DISC_SFO, "CATEGORY": "HG"}))
                (disc / "PS3_GAME" / "PARAM.SFO").write_bytes(make_sfo(DISC_SFO))
                (disc / "PS3_GAME" / "USRDIR" / "data.txt").write_text("Made-up data on the disc.")
                r = subprocess.run([self.runner, str(self.folder / "game.elf"), "--game", str(disc), "--folder", f"/dev_hdd0={disk}", *how],
                                   capture_output=True, timeout=120)
                self.assertEqual(r.stdout.decode(), (PROGRAMS / "game.txt").read_text(), how)
                self.assertRegex(r.stderr.decode(), r"ended exited code 0 ")
                self.assertIn("the game reports a problem with its data (type 2, 100 KB more needed, folder TESTDATA1)", r.stderr.decode())
                self.assertEqual(os.listdir(disk / "game"), ["OTHERGAME"])
                self.assertEqual(sorted(os.listdir(other)), ["PARAM.SFO", "USRDIR"])
        # a game on the console's disk: its folder is /dev_hdd0/game/<name>, its size is counted
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
            disk = pathlib.Path(t) / "disk"
            game = disk / "game" / "TESTHDD01"
            (game / "USRDIR").mkdir(parents=True)
            (game / "PARAM.SFO").write_bytes(make_sfo({**DISC_SFO, "CATEGORY": "HG"}))
            (game / "USRDIR" / "big").write_bytes(bytes(5000))
            r = subprocess.run([self.runner, str(self.folder / "game.elf"), "--game", str(game) + "/", "--folder", f"/dev_hdd0={disk}",
                                "--", "hdd"], capture_output=True, timeout=120)
            text = r.stdout.decode()
            for line in ("boot info 00000000\ntype 2\nfolder [TESTHDD01]", "boot check 00000000\ntype 2", "size KB 6\n", "folder [TESTHDD01]\n",
                         "title id 00000000\nis [TEST00001]", "size 00000000\nKB 6\n", "content [/dev_hdd0/game/TESTHDD01]\nusrdir [/dev_hdd0/game/TESTHDD01/USRDIR]", "delete itself 80010009\n",
                         "in small letters " + ("80010009" if (disk / "game" / "testhdd01").exists() else "80010006")):
                self.assertIn(line, text)
            self.assertEqual((game / "USRDIR" / "big").stat().st_size, 5000)
        # a damaged PARAM.SFO: the boot check refuses, and the log says why; a locked program isn't run
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
            disc = pathlib.Path(t)
            (disc / "PS3_GAME" / "USRDIR").mkdir(parents=True)
            good = make_sfo(DISC_SFO)
            (disc / "PS3_GAME" / "PARAM.SFO").write_bytes(good[:len(good) - 40])
            r = subprocess.run([self.runner, str(self.folder / "game.elf"), "--game", str(disc), "--", "hdd"], capture_output=True, timeout=120)
            self.assertIn("boot check 8001002A", r.stdout.decode())
            self.assertIn("PARAM.SFO is damaged", r.stderr.decode())
            (disc / "PS3_GAME" / "USRDIR" / "EBOOT.BIN").write_bytes(b"SCE\0" + bytes(1020))
            r = subprocess.run([self.runner, "--game", str(disc)], capture_output=True, timeout=60)
            self.assertRegex(r.stderr.decode(), r"ended not-readable ")
            r = subprocess.run([self.runner, "--game", str(disc / "PS3_GAME" / "USRDIR")], capture_output=True, timeout=60)
            self.assertEqual(r.returncode, 2)


# Library and id of the functions called below (PSL1GHT's export lists, as in game.c and ps3.h)
BOOT_CHECK, DELETE, EXIT = ("cellGame", 0xF52639EA), ("cellGame", 0xB367C6E3), ("sysPrxForUser", 0xE6F2C1E7)
NOT_A_NAME, NO_SUCH, NOT_ALLOWED = 0x80010002, 0x80010006, 0x80010009


def calls_program(calls):
    """A program that calls system functions one after the other and prints each answer as 4 raw bytes. Put together from
    instruction words, so that it needs no compiler for the console. calls: (function, argument...); an argument is a
    number, or bytes, which are put into memory and given by their address."""
    data = bytearray(8)

    def put(b):
        data.extend(bytes(-len(data) % 8))
        data.extend(b)
        return DATA + len(data) - len(b)

    def load(register, value):  # lis, ori
        return [0x3C000000 | register << 21 | value >> 16, 0x60000000 | register << 21 | register << 16 | value & 0xFFFF]

    answer = put(bytes(8))  # and behind it how much was written
    code, wishes = [], b""
    for (library, number), *arguments in [*calls, (EXIT, 0)]:
        # for each call an entry of its own in the list of wanted functions: library, id, the place for the function's address
        slot = put(bytes(4))
        wishes += struct.pack(">IHH9I", 0x2C000001, 9, 1, 0, 0, put(library.encode() + b"\0"), put(struct.pack(">I", number)), slot, 0, 0, 0, 0)
        for k, a in enumerate(arguments):
            code += load(3 + k, put(a) if isinstance(a, bytes) else a)
        code += [*load(12, slot), 0x818C0000, 0x816C0000, 0x804C0004, 0x7D6903A6, 0x4E800421]  # lwz 12,0(12); lwz 11,0(12); lwz 2,4(12); mtctr 11; bctrl
        code += [*load(12, answer), 0x906C0000]  # stw 3,0(12)
        code += [*load(3, 0), *load(4, answer), *load(5, 4), *load(6, answer + 4), *load(11, 403), 0x44000002]  # the console's output; sc
    first = put(wishes)
    parameters = put(struct.pack(">10I", 0x28, 0x1B434CEC, 0x330000, 0, 0, 0, first, first + len(wishes), 0, 0))
    data[:8] = struct.pack(">2I", CODE, 0)  # where it starts
    assert len(code) * 4 <= 0x2000  # (make_elf puts the data at 0x3000 in the file then)
    return make_elf(code, bytes(data), headers=[(0x60000002, 4, 0x3000 + parameters - DATA, parameters, 0, 0x28, 0x28)])


@unittest.skipUnless(CXX, "needs a C++ compiler")
class FoldersTest(unittest.TestCase):
    """What the console's function for deleting game data may delete, and the folders ps3_run --game takes. On every
    system: a Windows disk doesn't tell TESTHDD01 from testhdd01."""
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.temp.cleanup)
        cls.folder = pathlib.Path(cls.temp.name)
        cls.runner = str(cls.folder / ("ps3_run" + RUN))
        subprocess.run([*CXX, *CXX_OPTIONS, "-o", cls.runner, *ps3_run_objects(False)], check=True)

    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir=self.folder)
        self.addCleanup(temp.cleanup)
        self.disk = pathlib.Path(temp.name) / "disk"
        self.games = self.disk / "game"

    def make(self, folder, category):
        """A folder with a PARAM.SFO (category None: without one) and something the player wouldn't want to lose."""
        (folder / "USRDIR").mkdir(parents=True, exist_ok=True)
        (folder / "USRDIR" / "save").write_text("precious")
        if category:
            (folder / "PARAM.SFO").write_bytes(make_sfo({**DISC_SFO, "CATEGORY": category}))
        return folder

    def answers(self, game, *names):
        """What the console's function answers for each name, called by a program of that game."""
        program = self.folder / "calls.elf"
        program.write_bytes(calls_program([(DELETE, n.encode() + b"\0") for n in names]))
        r = subprocess.run([self.runner, str(program), "--game", str(game), "--folder", f"/dev_hdd0={self.disk}"], capture_output=True, timeout=60)
        self.assertRegex(r.stderr.decode(), r"ended exited code 0 ")
        self.assertEqual(len(r.stdout), 4 * len(names), r.stderr)
        return [hex(a) for a in struct.unpack(f">{len(names)}I", r.stdout)]

    def everything(self):
        return sorted(str(p.relative_to(self.disk)) for p in self.disk.rglob("*"))

    def disc(self):
        disc = self.disk.parent / "disc"
        self.make(disc / "PS3_GAME", "DG")
        return disc

    def test_names_that_lead_elsewhere(self):
        # every folder such a name could mean looks like game data, so that only the check of the name protects it
        for folder in (self.disk, self.games, self.disk / "x", self.games / "A" / "B", self.games / "DATA", self.games / ("a" * 32)):
            self.make(folder, "GD")
        before = self.everything()
        names = ("..", "", ".", "./", "../x", "../game/DATA", "A/B", "A\\B", "/", "DATA/", "DATA/USRDIR", "DATA/.", "DATA.", "DATA ", "a" * 32)
        self.assertEqual(self.answers(self.disc(), *names), [hex(NOT_A_NAME)] * len(names))
        self.assertEqual(self.everything(), before)

    def test_only_game_data(self):
        self.make(self.games / "OTHERGAME", "HG")
        self.make(self.games / "NOTHING01", None)
        damaged = self.make(self.games / "DAMAGED01", "GD") / "PARAM.SFO"
        damaged.write_bytes(damaged.read_bytes()[:-40])
        before = self.everything()
        self.make(self.games / "DATA00001", "GD")
        self.assertEqual(self.answers(self.disc(), "OTHERGAME", "NOTHING01", "DAMAGED01", "DATA00001", "DATA00001"),
                         [*[hex(NOT_ALLOWED)] * 3, "0x0", hex(NO_SUCH)])
        self.assertEqual(self.everything(), before)

    def test_the_game_that_runs(self):
        # its PARAM.SFO says "GD" here, so that only the comparison with the running game protects it
        game = self.make(self.games / "TESTHDD01", "GD")
        if os.name == "nt":
            import _winapi
            _winapi.CreateJunction(str(game), str(self.games / "ALIAS"))
        else:
            (self.games / "ALIAS").symlink_to(game)
        before = self.everything()
        self.make(self.games / "DATA00001", "GD")
        small = NOT_ALLOWED if (self.games / "testhdd01").exists() else NO_SUCH  # is it the same folder on this disk?
        if os.name == "nt":
            self.assertEqual(small, NOT_ALLOWED)
        self.assertEqual(self.answers(game, "TESTHDD01", "testhdd01", "ALIAS", "DATA00001"), [hex(NOT_ALLOWED), hex(small), hex(NOT_ALLOWED), "0x0"])
        self.assertEqual(self.everything(), before)

    def test_a_folder_with_a_japanese_name(self):
        # named only by "." (as an argument such a name may not fit Windows' code page), first without a program
        for name, category in (("\u30b2\u30fc\u30e0", "HG"), ("\u30c7\u30a3\u30b9\u30af", "DG")):
            game = self.disk / name
            inside = self.make(game / "PS3_GAME" if category == "DG" else game, category)
            r = subprocess.run([self.runner, "--game", "."], cwd=game, capture_output=True, timeout=60)
            self.assertEqual(r.returncode, 2, r.stderr)
            self.assertIn(str((inside / "USRDIR" / "EBOOT.BIN").relative_to(self.disk)), r.stderr.decode())
            places = [bytes(4), bytes(4), bytes(12), bytes(32)]
            (inside / "USRDIR" / "EBOOT.BIN").write_bytes(calls_program([(BOOT_CHECK, *places)]))
            r = subprocess.run([self.runner, "--game", "."], cwd=game, capture_output=True, timeout=60)
            self.assertEqual((r.stdout, r.returncode), (bytes(4), 0), r.stderr)

CARD_RUN = pathlib.Path(os.environ.get("RECOMP_PS3_CARD_RUN") or ROOT / "out" / ("recomparch_ps3_card_run" + (".exe" if os.name == "nt" else "")))


@unittest.skipUnless(CARD_RUN.is_file() and (GCC or gcc_in_wsl() or os.environ.get("RECOMP_PS3_TRIANGLES")), "recomparch_ps3_card_run is not built, or no powerpc64-linux-gnu-gcc (or triangles.elf in $RECOMP_PS3_TRIANGLES)")
class CardTest(unittest.TestCase):
    """The same triangles with the PC's graphics card: against what they are meant to be, and each drawing against the processor's."""

    @unittest.skipUnless(GCC or gcc_in_wsl(), "needs powerpc64-linux-gnu-gcc (Windows: in WSL)")
    def test_memory_that_changes_hands(self):
        """A picture the card still holds must not come back into memory that belongs to somebody else by now, or to nobody."""
        want = (PROGRAMS / "held.txt").read_text()
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
            elf = pathlib.Path(t) / "held.elf"
            build_program("held", elf)
            for how in ([], ["--card-each"], ["--card"]):
                r = subprocess.run([str(CARD_RUN), str(elf), *how], capture_output=True, timeout=120)
                if r.returncode == 3:
                    self.skipTest(r.stderr.decode().strip())
                self.assertEqual((r.returncode, r.stdout.decode()), (0, want), (how, r.stderr.decode()))

    @unittest.skipUnless(GCC or gcc_in_wsl(), "needs powerpc64-linux-gnu-gcc (Windows: in WSL)")
    def test_a_card_that_fails(self):
        """The processor goes on: the pictures after the failure are its own, to the byte."""
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
            t = pathlib.Path(t)
            elf = t / "triangles.elf"
            build_program("triangles", elf)
            pictures = {}
            for name, how in (("processor", []), ("first", ["--card-fails", "1", "--card"]), ("third", ["--card-fails", "3", "--card"]), ("each", ["--card-fails", "2", "--card-each"])):
                (t / name).mkdir()
                r = subprocess.run([str(CARD_RUN), str(elf), "--pictures", str(t / name), *how], capture_output=True, timeout=300)
                if r.returncode == 3:
                    self.skipTest(r.stderr.decode().strip())
                self.assertEqual(r.returncode, 0, r.stderr.decode())
                self.assertEqual(r.stderr.decode().count("the card is given up"), 1 if how else 0, r.stderr.decode())
                pictures[name] = [(t / name / f"{n}.ppm").read_bytes() for n in range(5)]
            for name in ("first", "third", "each"):
                self.assertTrue(pictures[name][4] == pictures["processor"][4], name)

    def table(self, parts, *options):
        """Parts of ps3_drawings.py's table, with the card: what is wrong, and what was said."""
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
            elf = pathlib.Path(t) / "list.elf"
            build_program("list", elf)
            r = subprocess.run([str(CARD_RUN), str(elf), "--card"], capture_output=True, timeout=120)  # (without a table it ends at once)
            if r.returncode == 3:
                self.skipTest(r.stderr.decode().strip())
            wrong, said, _ = ps3_drawings.run([CARD_RUN, elf, *options], t, close=300, parts=parts)
        return wrong, said

    @unittest.skipUnless(GCC or gcc_in_wsl(), "needs powerpc64-linux-gnu-gcc (Windows: in WSL)")
    def test_numbers_a_card_must_not_get(self):
        """Clearings beyond the largest target, points and depths whose numbers are none: the same as the processor makes of them."""
        for how in ("--card", "--card-each"):
            wrong, said = self.table((ps3_drawings.stencil_and_depth, ps3_drawings.points_and_lines, ps3_drawings.beyond_the_largest,
                                     ps3_drawings.lines_longer_than_their_pitch), how)
            self.assertEqual(wrong, [], (how, said))
            self.assertNotIn("no card may get", said)  # (some cards make the right thing of a size that is none)

    @unittest.skipUnless(GCC or gcc_in_wsl(), "needs powerpc64-linux-gnu-gcc (Windows: in WSL)")
    def test_too_many_turns_for_a_card(self):
        for how in ("--card", "--card-each"):
            wrong, said = self.table((ps3_drawings.too_many_turns,), "--most-work", "100000", how)
            self.assertEqual(wrong, [], (how, said))
            self.assertIn("with this many turns on the graphics card", said)

    @unittest.skipUnless(GCC or gcc_in_wsl(), "needs powerpc64-linux-gnu-gcc (Windows: in WSL)")
    def test_too_many_numbers_for_a_card(self):
        for how in ("--card", "--card-each"):
            wrong, said = self.table((ps3_drawings.many_numbers,), how)
            self.assertEqual(wrong, [], (how, said))
            most = int(re.search(r"a small program may have (\d+) numbers of its own", said).group(1))
            self.assertGreater(most, 900, said)  # (every Vulkan card has 16 KiB)
            self.assertEqual("this many numbers of its own on the graphics card" in said, most < 4090, said)

    def run_card(self, how, folder):
        elf = os.environ.get("RECOMP_PS3_TRIANGLES")
        if not elf:
            elf = pathlib.Path(folder) / "triangles.elf"
            build_program("triangles", elf)
        # (Mesa's Vulkan for the processor takes short cuts with textures, up to 12 of 255 off; told not to, it is as exact as a card)
        env = {**os.environ, "GALLIVM_PERF": "no_quad_lod,no_aos_sampling"}
        r = subprocess.run([str(CARD_RUN), str(elf), "--pictures", str(folder), how], capture_output=True, timeout=300, env=env)
        said = r.stderr.decode()
        if r.returncode == 3 and "card: " in said:
            self.skipTest(said.strip())
        self.assertEqual(r.returncode, 0, said)
        # (depth on a slope: corners are rounded to 1/256 of a pixel, each side in its own way. A step of 16 bits is allowed.
        # And half of 63 is 31 or 32 of the green in 5, 6 and 5 bits, two pixels of it)
        may = {"in the middle": 0x10000, "16 bits": 0x200020} if how != "--card-check" else {}
        got, want = r.stdout.decode().splitlines(), (PROGRAMS / "triangles.txt").read_text().splitlines()
        self.assertEqual([line.rsplit(" ", 1)[0] for line in got], [line.rsplit(" ", 1)[0] for line in want])
        for a, b in zip(got, want):
            self.assertLessEqual(abs(int(a.rsplit(" ", 1)[1], 16) - int(b.rsplit(" ", 1)[1], 16)), may.get(a.rsplit(" ", 1)[0], 0), said)
        m = re.search(r"card-check all: (\d+) drawings, (\d+) of them by the processor only; (\d+) pixels, (\d+) off by one, (\d+) by more, (\d+) depths too far off", said)
        self.assertTrue(m, said)
        return [int(n) for n in m.groups()], said

    def test_pictures(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
            (drawings, by_processor, *_), said = self.run_card("--card", t)
            self.assertEqual((drawings, by_processor), (77, 1), said)  # (the one: loops in each other, 16 million turns a pixel)
            check_triangles(self, [(pathlib.Path(t) / f"{n}.ppm").read_bytes() for n in range(5)], 1)  # (a half of 255 is 127 on one card, 128 on another)

    def test_pictures_stay_on_the_card(self):
        """--card leaves targets on the card until somebody looks at them, --card-each brings them back after every drawing: the same pictures."""
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as a, tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as b:
            kept, each = self.run_card("--card", a), self.run_card("--card-each", b)
            self.assertEqual(kept[0], each[0])
            for n in range(5):
                self.assertTrue((pathlib.Path(a) / f"{n}.ppm").read_bytes() == (pathlib.Path(b) / f"{n}.ppm").read_bytes(), f"picture {n}")

    def test_each_drawing(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
            (drawings, _, pixels, one, more, depth), said = self.run_card("--card-check", t)
            self.assertEqual(drawings, 77)
            self.assertGreater(pixels, 5_000_000)
            # where a program decides ("if", "discard") a pixel on the line may go either way: that is all of the 35 seen
            self.assertLess(one, 60000, said)  # (NVIDIA's 33,763: halves again)
            self.assertLess(more, 100, said)
            self.assertEqual(depth, 0, said)


if __name__ == "__main__":
    unittest.main()
