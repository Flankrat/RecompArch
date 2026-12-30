# SPDX-License-Identifier: GPL-3.0-or-later
"""PlayStation 3: the helper processors (SPUs), PNG and JPEG files, save data, dialogs, and more of the graphics library.

Programs, compilers and the runner as in test_ps3_system.py. The picture files are made here, by an encoder of our own that
knows nothing of runtime/ps3/loader/picture_file.cpp, and the pixels they must give are worked out from what went in."""
import contextlib
import math
import os
import pathlib
import random
import re
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import zlib

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "tests"))
import cxx_compiler  # noqa: E402
import test_ps3_system as system  # noqa: E402

CXX = cxx_compiler.find_cxx()
PROGRAMS = system.PROGRAMS


@contextlib.contextmanager
def nobody_reads(path):
    """The file can't be read meanwhile. Gives False where that can't be done (Linux: root reads everything)."""
    if os.name == "nt":
        import ctypes
        k = ctypes.WinDLL("kernel32", use_last_error=True)
        k.CreateFileW.restype = ctypes.c_void_p
        k.CreateFileW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
        k.CloseHandle.argtypes = [ctypes.c_void_p]
        handle = k.CreateFileW(str(path), 0x80000000, 0, None, 3, 0, None)  # to read, shared with nobody
        if handle in (None, ctypes.c_void_p(-1).value):
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            yield True
        finally:
            k.CloseHandle(handle)
        return
    mode = path.stat().st_mode
    path.chmod(0)
    try:
        yield not os.access(path, os.R_OK)
    finally:
        path.chmod(mode)


def tearDownModule():
    system.s_built.cleanup()


@unittest.skipUnless(CXX and (system.GCC and os.name == "posix" or system.gcc_in_wsl()), "needs powerpc64-linux-gnu-gcc (Windows: in WSL) and a C++ compiler")
class MoreTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(cls.temp.cleanup)
        cls.folder = pathlib.Path(cls.temp.name)
        cls.runner = str(cls.folder / ("ps3_run" + system.RUN))
        subprocess.run([*CXX, *system.CXX_OPTIONS, "-o", cls.runner, *system.ps3_run_objects(False)], check=True)
        for name in ("spus", "shown", "saves", "more", "basics"):
            system.build_program(name, cls.folder / f"{name}.elf")

    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir=self.folder, ignore_cleanup_errors=True)
        self.addCleanup(temp.cleanup)
        self.disk = pathlib.Path(temp.name)

    def run_program(self, name, *options, arguments=(), end="exited"):
        r = subprocess.run([self.runner, str(self.folder / f"{name}.elf"), "--folder", f"/dev_hdd0={self.disk}", *options, "--", *arguments], capture_output=True, timeout=300)
        said = r.stderr.decode()
        m = re.search(r"ended (\S+) code (-?\d+) hash (\w+)", said)
        self.assertTrue(m and m.group(1) == end, said)
        return r.stdout.decode(), said, m.group(3)

    # ---------------------------------------------------------------- the helper processors
    def test_their_instructions(self):
        exe = self.folder / ("spu_test" + system.RUN)
        subprocess.run([*CXX, *system.CXX_OPTIONS, f"-I{ROOT / 'runtime'}", "-o", str(exe), str(ROOT / "tools/ps3_test/spu_test.cpp")], check=True)
        r = subprocess.run([str(exe)], capture_output=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stdout.decode()[-3000:] + r.stderr.decode()[-3000:])

    def test_helper_processors(self):
        want = (PROGRAMS / "spus.txt").read_text(encoding="utf-8")
        text, said, first = self.run_program("spus")
        self.assertEqual(text, want, said)
        self.assertEqual(self.run_program("spus")[2], first)  # the very same turns
        others = {self.run_program("spus", "--seed", str(seed))[::2] for seed in range(1, 9)}
        self.assertEqual({t for t, _ in others}, {want})
        self.assertGreater(len(others), 6)
        for argument, why in (("e", "ran into empty memory"), ("w", "isn't an instruction"), ("d", "stopped itself (code FFFF")):
            self.assertIn(why, self.run_program("spus", arguments=(argument,), end="fault")[1])
        # transfers that begin well and run over the end: stopped before anything is moved, not by the PC's own check of its memory
        self.assertRegex(self.run_program("spus", arguments=("m",), end="fault")[1], r"An SPU thread of the program used memory that isn't there: address \w{8}, 16384 bytes")
        self.assertIn("reached for a place that isn't there (code 0040,", self.run_program("spus", arguments=("n",), end="fault")[1])

    # ---------------------------------------------------------------- pictures
    @staticmethod
    def colour(x, y):  # what the test pictures show: slopes, an edge, some noise; and how solid
        noise = (x * 7919 + y * 104729) % 31
        return (x * 6 % 256, y * 5 % 256, (200 if (x // 8 + y // 8) % 2 else 40) + noise), (x * 9 + y * 3) % 256

    @staticmethod
    def png(width, height, kind, depth, interlaced=False, palette=b"", clear=b"", value=None, pieces=1, hurt=None):
        """value(x, y): the numbers of a pixel as the file has them. The five filters take turns."""
        parts = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[kind]
        raw = b""
        passes = [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)] if interlaced else [(0, 0, 1, 1)]
        for left, top, dx, dy in passes:
            columns, before = range(left, width, dx), None
            if not columns:
                continue
            for number, y in enumerate(range(top, height, dy)):
                bits = "".join(f"{v:0{depth}b}" for x in columns for v in value(x, y))
                line = int(bits.ljust((len(bits) + 7) // 8 * 8, "0"), 2).to_bytes((len(bits) + 7) // 8, "big")
                before = before or bytes(len(line))
                back, how, out = max(parts * depth // 8, 1), number % 5, bytearray()
                for k, v in enumerate(line):
                    a, b, c = line[k - back] if k >= back else 0, before[k], before[k - back] if k >= back else 0
                    p = a + b - c
                    nearest = min((abs(p - a), 0, a), (abs(p - b), 1, b), (abs(p - c), 2, c))[2]
                    out.append((v - (0, a, b, (a + b) // 2, nearest)[how]) & 255)
                raw += bytes([how]) + out
                before = line
        packed = zlib.compress(raw, 9 if hurt is None else 0)
        step = len(packed) // pieces + 1

        def chunk(name, data):
            return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))
        out = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, depth, kind, 0, 0, interlaced))
        out += chunk(b"PLTE", palette) if palette else b""
        out += chunk(b"tRNS", clear) if clear else b""
        out += b"".join(chunk(b"IDAT", packed[k:k + step]) for k in range(0, len(packed), step))
        return out + chunk(b"IEND", b"")

    def shown(self, name, how):
        data = (self.disk / f"{name}.{how}").read_bytes()
        width, height = struct.unpack(">II", data[:8])
        return width, height, data[8:]

    def show(self, *wishes):
        text, said, _ = self.run_program("shown", arguments=wishes)
        self.assertEqual(text, "".join(w + " 00000000\n" for w in wishes), said)

    def test_png(self):
        colour = self.colour
        w, h = 45, 37
        palette = [(k * 3 % 256, 255 - k, k * k % 256) for k in range(256)]
        kinds = {  # name: file type, bits, what the file says for a pixel, and what comes out as red, green, blue, alpha
            "rgb8": (2, 8, lambda x, y: colour(x, y)[0], lambda v: (*v, 255)),
            "rgba8": (6, 8, lambda x, y: (*colour(x, y)[0], colour(x, y)[1]), lambda v: v),
            "rgb16": (2, 16, lambda x, y: tuple(c * 256 + 99 for c in colour(x, y)[0]), lambda v: (*(c >> 8 for c in v), 255)),
            "ga8": (4, 8, lambda x, y: (colour(x, y)[0][2], colour(x, y)[1]), lambda v: (v[0], v[0], v[0], v[1])),
            **{f"g{d}": (0, d, lambda x, y, d=d: ((x + y) % (1 << d),), lambda v, d=d: (*[v[0] * 255 // ((1 << d) - 1)] * 3, 255)) for d in (1, 2, 4, 8)},
            **{f"p{d}": (3, d, lambda x, y, d=d: ((x * 5 + y) % (1 << d),), lambda v: (*palette[v[0]], max(255 - 20 * v[0], 0) if v[0] < 5 else 255)) for d in (1, 2, 4, 8)},
        }
        wishes = []
        for name, (kind, depth, value, _) in kinds.items():
            for interlaced in (False, True):
                bits = b"".join(map(bytes, palette[:1 << depth])) if kind == 3 else b""
                clear = bytes(max(255 - 20 * k, 0) for k in range(min(5, 1 << depth))) if kind == 3 else b""
                file = f"{name}{'i' if interlaced else ''}.png"
                (self.disk / file).write_bytes(self.png(w, h, kind, depth, interlaced, bits, clear, value, pieces=3))
                wishes.append(f"a:{file}")
        others = ("r", "b", "g", "h", "ru", "af", "am", "ac", "as", "rcus")
        self.show(*wishes, *(f"{how}:rgba8.png" for how in others))
        for name, (_, _, value, out) in kinds.items():
            for i in ("", "i"):
                want = b"".join(bytes((a, r, g, b)) for y in range(h) for x in range(w) for r, g, b, a in [out(value(x, y))])
                self.assertTrue(self.shown(f"{name}{i}.png", "a") == (w, h, want), name + i)
        grey = lambda r, g, b: (r * 299 + g * 587 + b * 114 + 500) // 1000  # noqa: E731
        form = {"a": lambda r, g, b, a: (a, r, g, b), "r": lambda r, g, b, a: (r, g, b, a), "b": lambda r, g, b, a: (r, g, b), "g": lambda r, g, b, a: (grey(r, g, b),),
                "h": lambda r, g, b, a: (grey(r, g, b), a)}
        for how in others:
            lines = range(h - 1, -1, -1) if "u" in how else range(h)
            want = b"".join(bytes(form[how[0]](*colour(x, y)[0], 0x5A if "f" in how else colour(x, y)[1])) for y in lines for x in range(w))
            self.assertTrue(self.shown("rgba8.png", how) == (w, h, want), how)

    def test_damaged_files(self):
        good = {"x.png": self.png(20, 20, 2, 8, value=lambda x, y: self.colour(x, y)[0], hurt=True), "x.jpg": Jpeg(33, 25, self.colour).file()}
        for name, data in good.items():
            for k in range(0, len(data), 1 if len(data) < 60 else len(data) // 60):
                # cut there, and one byte wrong there: an answer comes, right or not; nothing breaks
                (self.disk / f"c{k}.{name[-3:]}").write_bytes(data[:k])
                (self.disk / f"w{k}.{name[-3:]}").write_bytes(data[:k] + bytes([data[k] ^ 0x5F]) + data[k + 1:])
            files = sorted(p.name for p in self.disk.glob(f"[cw]*.{name[-3:]}"))
            text, _, _ = self.run_program("shown", arguments=[f"am:{f}" for f in files])
            self.assertEqual(len(text.splitlines()), len(files))
            self.assertRegex(text, rf"am:c{len(data) // 60}\.{name[-3:]} 8061")
        header = bytearray(good["x.png"])
        struct.pack_into(">II", header, 16, 0x7FFFFFFF, 0x7FFFFFFF)  # larger than any memory
        struct.pack_into(">I", header, 29, zlib.crc32(header[12:29]))
        (self.disk / "large.png").write_bytes(header)
        self.assertRegex(self.run_program("shown", arguments=["am:large.png"])[0], "80611")

    def test_png_that_copies_from_before_its_start(self):
        """Packed bytes may repeat what came up to 32 KiB before. Here the very first ones do, where nothing is yet."""
        bits = "1" + "10" + "0000001" + "11101" + "0" * 13 + "0000000"  # the last block, fixed codes; 3 bytes from 24,577 back; the end
        packed = int(bits[::-1], 2).to_bytes(4 + len(bits) // 32, "little")
        chunk = lambda name, data: struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))  # noqa: E731
        head = chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 4, 8, 0, 0, 0, 0))
        (self.disk / "far.png").write_bytes(b"\x89PNG\r\n\x1a\n" + head + chunk(b"IDAT", b"\x78\x01" + packed) + chunk(b"IEND", b""))
        self.assertEqual(self.run_program("shown", arguments=["am:far.png"])[0], "am:far.png 80611202\n")

    def test_a_program_that_meddles_between_strips(self):
        """The function that gets the strips reads the header again and wishes for other pixels: this picture goes on as it began."""
        (self.disk / "x.png").write_bytes(self.png(45, 33, 6, 8, value=lambda x, y: (*self.colour(x, y)[0], self.colour(x, y)[1])))
        (self.disk / "x.jpg").write_bytes(Jpeg(45, 33, self.colour).file())
        self.show("as:x.png", "asi:x.png", "as:x.jpg", "asi:x.jpg")
        for name in ("x.png", "x.jpg"):
            self.assertTrue(self.shown(name, "asi") == self.shown(name, "as"), name)
        # 32 times 2^61 is 0 in 64 bits: the lines would seem to fit
        self.assertEqual(self.run_program("shown", arguments=["ap:x.png", "ap:x.jpg"])[0], "ap:x.png 80611203\nap:x.jpg 80611103\n")

    def test_jpeg_tables_that_are_too_long(self):
        """A table of codes holds 256 at most, and no more than its piece of the file has. Behind the wrong one come right ones: they don't mend it."""
        good = Jpeg(45, 37, self.colour).file()
        at = good.index(b"\xff\xc4")
        table = lambda first, second, there: struct.pack(">BBH", 255, 0xC4, 19 + there) + b"\x03" + bytes([0] * 7 + [first] + [0] * 7 + [second]) + bytes(there)  # noqa: E731
        for name, piece in (("full", table(200, 56, 256)), ("long", table(200, 57, 257)), ("longest", table(255, 255, 510)), ("short", table(200, 56, 255))):
            (self.disk / f"{name}.jpg").write_bytes(good[:at] + piece + good[at:])
        (self.disk / "good.jpg").write_bytes(good)
        text = self.run_program("shown", arguments=["am:good.jpg", "am:full.jpg", "am:long.jpg", "am:longest.jpg", "am:short.jpg"])[0].splitlines()
        self.assertEqual(text[1].replace("full", "good"), text[0])
        self.assertNotIn(" 8061", text[0])
        for line in text[2:]:
            self.assertRegex(line, r"^am:\w+\.jpg 8061")

    def test_jpeg_whose_brightness_adds_up(self):
        """Each square says how much brighter it is than the last. 70,000 times the most is more than 32 bits hold: no crash (a checker for such sums looks here)."""
        frame = struct.pack(">BHHB", 8, 2240, 2000, 1) + bytes([1, 0x11, 0])
        counts = bytes([0, 1] + [0] * 14)
        out = b"\xff\xd8"
        for name, data in ((0xDB, bytes([0]) + b"\1" * 64), (0xC0, frame), (0xC4, b"\x00" + counts + b"\x0f"), (0xC4, b"\x10" + counts + b"\0"), (0xDA, bytes([1, 1, 0, 0, 63, 0]))):
            out += struct.pack(">BBH", 255, name, len(data) + 2) + data
        bits = int(("00" + "1" * 15 + "00") * 8, 2).to_bytes(19, "big") * (70000 // 8)  # 15 ones: 32767 more; nothing else in the square
        (self.disk / "sum.jpg").write_bytes(out + bits.replace(b"\xff", b"\xff\0") + b"\xff\xd9")
        self.assertRegex(self.run_program("shown", arguments=["am:sum.jpg"])[0], r"^am:sum\.jpg \w+")

    def test_jpeg_with_too_many_scans(self):
        """Scans without anything in them cost a few bytes each and go over the whole picture: after 100 it is enough."""
        good = Jpeg(45, 37, self.colour, progressive=True).file()
        at, empty = good.index(b"\xff\xda"), struct.pack(">BBH", 255, 0xDA, 8) + bytes([1, 1, 0, 0, 0, 1])
        for name, count in (("some", 60), ("many", 100)):
            (self.disk / f"{name}.jpg").write_bytes(good[:at] + empty * count + good[at:])
        (self.disk / "good.jpg").write_bytes(good)
        self.show("a:some.jpg", "a:many.jpg", "a:good.jpg")
        self.assertTrue(self.shown("some.jpg", "a") == self.shown("good.jpg", "a"))
        self.assertEqual(set(self.shown("many.jpg", "a")[2]), {0x5A, 128})  # nothing but grey

    def test_jpeg(self):
        makes = {
            "plain": Jpeg(45, 37, self.colour), "small": Jpeg(1, 1, self.colour), "halves": Jpeg(50, 41, self.colour, sampling=((2, 2), (1, 1), (1, 1))),
            "wide": Jpeg(50, 41, self.colour, sampling=((2, 1), (1, 1), (1, 1)), restart=3), "grey": Jpeg(45, 37, self.colour, sampling=((1, 1),)),
            "later": Jpeg(45, 37, self.colour, progressive=True), "laterhalves": Jpeg(50, 41, self.colour, sampling=((2, 2), (1, 1), (1, 1)), progressive=True, restart=2),
        }
        for name, j in makes.items():
            (self.disk / f"{name}.jpg").write_bytes(j.file())
        self.show(*(f"a:{name}.jpg" for name in makes), "ac:plain.jpg", "as:plain.jpg", "bu:plain.jpg", "a2:halves.jpg", "a8:halves.jpg", "g:grey.jpg", "r:later.jpg")
        for name, j in makes.items():
            width, height, got = self.shown(f"{name}.jpg", "a")
            self.assertEqual((width, height), (j.width, j.height))
            want = j.pixels()
            worst = max(abs(got[4 * k + 1 + c] - want[k][c]) for k in range(width * height) for c in range(3))
            self.assertLessEqual(worst, 2, name)
            self.assertEqual(set(got[::4]), {0x5A})
        plain = self.shown("plain.jpg", "a")
        self.assertTrue(self.shown("plain.jpg", "ac") == plain and self.shown("plain.jpg", "as") == plain)
        w, h, upside = self.shown("plain.jpg", "bu")
        self.assertTrue(all(upside[(y * w + x) * 3:][:3] == plain[2][((h - 1 - y) * w + x) * 4 + 1:][:3] for y in range(h) for x in range(w)))
        for scale in (2, 8):
            w, h, small = self.shown("halves.jpg", f"a{scale}")
            large = self.shown("halves.jpg", "a")
            self.assertEqual((w, h), (-(-50 // scale), -(-41 // scale)))
            for y in range(h):
                for x in range(w):
                    from_ = [large[2][(v * 50 + u) * 4 + 1] for v in range(y * scale, min(y * scale + scale, 41)) for u in range(x * scale, min(x * scale + scale, 50))]
                    self.assertLessEqual(abs(small[(y * w + x) * 4 + 1] - sum(from_) / len(from_)), 1)

    # ---------------------------------------------------------------- save data
    def saves(self, *arguments, **more):
        return self.run_program("saves", arguments=arguments, **more)

    def test_save_data(self):
        text, said, _ = self.saves("all")
        self.assertEqual(text, (PROGRAMS / "saves.txt").read_text(encoding="utf-8"), said)
        # twice the program wants the player to choose among older saves, without a new one
        told = re.findall(r'^told the player: An older save was written over: .*: "(.*)"\.\s*$', said, re.M)
        self.assertEqual(told, ["The sixth", "The sixth"], said)
        root = self.disk / "home/00000001/savedata"
        self.assertEqual(sorted(p.name for p in root.iterdir()), ["TEST00001-A", "TEST00001-B"])
        a = root / "TEST00001-A"
        self.assertEqual({p.name: p.read_bytes() for p in a.iterdir() if p.name != "PARAM.SFO"}, {"DATA.BIN": b"seventh"})
        self.assertEqual((root / "TEST00001-B/ICON0.PNG").read_bytes(), b"not really a picture")
        sfo = (a / "PARAM.SFO").read_bytes()
        for part in (b"CATEGORY\0", b"SD\0", b"The seventh\0", b"some words\0", b"TEST00001-A\0"):
            self.assertIn(part, sfo)

    def test_a_save_that_was_interrupted(self):
        """The old one has gone aside, the new one isn't in its place yet: the old one comes back, and half a new one doesn't count."""
        self.saves("save", "one")
        root = self.disk / "home/00000001/savedata"
        here = root / "TEST00001-K"
        here.rename(root / ".TEST00001-K.old")
        (root / ".TEST00001-K.new").mkdir()
        (root / ".TEST00001-K.new/DATA.BIN").write_bytes(b"ha")
        self.assertIn("read: one\n", self.saves("load")[0])
        self.assertEqual([p.name for p in root.iterdir()], ["TEST00001-K"])
        # both are there: the new one was in its place already
        (root / ".TEST00001-K.old").mkdir()
        (root / ".TEST00001-K.old/DATA.BIN").write_bytes(b"older")
        self.assertIn("read: one\n", self.saves("load")[0])
        self.assertEqual([p.name for p in root.iterdir()], ["TEST00001-K"])

    def test_kills_while_saving(self):
        """A program that saves all the time is killed 24 times: what is there then is one whole save, never a mixture."""
        self.saves("save", "begin")
        elf = str(self.folder / "saves.elf")
        chance, seen = random.Random(3), set()
        for turn in range(24):
            p = subprocess.Popen([self.runner, elf, "--folder", f"/dev_hdd0={self.disk}", "--", "always"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            with self.assertRaises(subprocess.TimeoutExpired):
                p.wait(chance.uniform(0.05, 0.5))
            p.kill()
            p.wait()
            text = self.saves("whole")[0]
            self.assertRegex(text, r"^whole: (5|4096)\n$", turn)
            seen.add(text)
        self.assertIn("whole: 4096\n", seen)

    def test_a_save_is_never_gone(self):
        """Looked at all the time while a program saves: the save, or the old one beside it, is always there."""
        self.saves("save", "begin")
        root = self.disk / "home/00000001/savedata"
        here, old = str(root / "TEST00001-K"), str(root / ".TEST00001-K.old")
        p = subprocess.Popen([self.runner, str(self.folder / "saves.elf"), "--folder", f"/dev_hdd0={self.disk}", "--", "always"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        end, gone, looks = time.monotonic() + 4, 0, 0
        while time.monotonic() < end:
            looks += 1
            # (asked one after the other: it may come back between two questions, so it is gone only if several in a row say so)
            gone += not any(os.path.exists(f) for f in (here, old, here, old, here))
        p.kill()
        p.wait()
        self.assertEqual(gone, 0, f"of {looks} looks")

    def test_a_damaged_save(self):
        self.saves("save", "one")
        save = self.disk / "home/00000001/savedata/TEST00001-K"
        (save / "PARAM.SFO").write_bytes(b"nonsense")
        self.assertIn("load 8002B406", self.saves("load")[0])
        self.assertEqual((save / "DATA.BIN").read_bytes(), b"one")

    def refused(self, *options):
        """The save "one" is there, and "two" can't take its place."""
        root = self.disk / "home/00000001/savedata"
        before = {p.name: p.stat().st_size for p in (root / "TEST00001-K").iterdir()}
        text, said, _ = self.run_program("saves", *options, arguments=("save", "two"))
        self.assertIn("auto_save2 8002B402\n", text, said)
        self.assertEqual([p.name for p in root.iterdir()], ["TEST00001-K"])
        self.assertEqual({p.name: p.stat().st_size for p in (root / "TEST00001-K").iterdir()}, before)
        return said

    def test_a_save_with_a_file_that_cannot_be_read(self):
        """Such a file would be missing in the new save, or empty: the older save stays."""
        self.saves("save", "one")
        save = self.disk / "home/00000001/savedata/TEST00001-K"
        with open(save / "LARGE.BIN", "wb") as f:
            f.truncate((256 << 20) + 1)  # one more than is read
        said = self.refused()
        self.assertRegex(said, r"told the player: The game couldn't save: TEST00001-K .*: LARGE\.BIN\.")
        self.assertIn("load 8002B402", self.saves("load")[0])
        (save / "LARGE.BIN").unlink()
        for name in ("DATA.BIN", "PARAM.SFO"):
            with nobody_reads(save / name) as closed:
                if closed:
                    self.assertIn(name, self.refused())
            self.assertIn("read: one\n", self.saves("load")[0])
        self.assertIn("auto_save2 00000000\n", self.saves("save", "two")[0])  # and now it can
        self.assertIn("read: two\n", self.saves("load")[0])

    @unittest.skipIf(os.name == "nt", "Windows has no simple way to keep a folder from being listed")
    def test_a_save_whose_folder_cannot_be_listed(self):
        """What wasn't seen would be missing in the new save: the older one stays."""
        self.saves("save", "one")
        save = self.disk / "home/00000001/savedata/TEST00001-K"
        save.chmod(0o300)  # what is in it can be used, but not listed
        try:
            if os.access(save, os.R_OK):
                self.skipTest("root lists everything")
            text, said, _ = self.saves("save", "two")
        finally:
            save.chmod(0o700)
        self.assertIn("auto_save2 8002B402\n", text, said)
        self.assertRegex(said, r"told the player: The game couldn't save: TEST00001-K .*\(its folder: ")
        self.assertIn("read: one\n", self.saves("load")[0])

    def test_a_file_that_cannot_be_written(self):
        """The disk is full at a file of the game, or at PARAM.SFO: no error may be passed over."""
        self.saves("save", "one")
        for name in ("DATA.BIN", "PARAM.SFO"):
            self.assertIn("TEST00001-K was not saved", self.refused("--fail-write", name))
            self.assertIn("read: one\n", self.saves("load")[0])

    def test_what_games_ask_first(self):
        want = (PROGRAMS / "basics.txt").read_text(encoding="utf-8")
        second = pathlib.Path(tempfile.mkdtemp(dir=self.disk.parent))
        for how in ((), ("--seed", "4")):
            text, said, _ = self.run_program("basics", "--folder", f"/dev_hdd1={second / str(len(how))}", *how)
            self.assertEqual(text, want, said)
        self.assertEqual(list(self.disk.iterdir()), [])

    # ---------------------------------------------------------------- dialogs, memory put aside, the graphics library
    def test_more_functions(self):
        want = (PROGRAMS / "more.txt").read_text(encoding="utf-8")
        for how in ((), ("--seed", "2")):
            text, said, _ = self.run_program("more", *how)
            self.assertEqual(text, want, said)
            self.assertIn('dialog, not shown yet: "Really?"', said)
            for question, answer in (("Really?", "yes"), ("Really delete?", "no")):
                self.assertRegex(said, rf'told the player: The game asked a question: "{re.escape(question)}" .* {answer}\.')


# ---------------------------------------------------------------- a JPEG encoder, as the standard (ITU T.81) describes the format
ZIGZAG = sorted(range(64), key=lambda k: (k // 8 + k % 8, k // 8 if (k // 8 + k % 8) % 2 else k % 8))
COS = [[math.cos((2 * x + 1) * u * math.pi / 16) * (math.sqrt(0.125) if u == 0 else 0.5) for u in range(8)] for x in range(8)]


class Jpeg:
    """sampling: one pair for each part (brightness, two colours). Every code has 8 or 16 bits: a plain table fits all files."""

    def __init__(self, width, height, colour, sampling=((1, 1), (1, 1), (1, 1)), progressive=False, restart=0):
        self.width, self.height, self.sampling, self.progressive, self.restart = width, height, sampling, progressive, restart
        self.most = tuple(max(s[k] for s in sampling) for k in (0, 1))
        self.quant = [[3 + k % 8 // 2 + k // 8 // 2 for k in range(64)], [4 + (k % 8 + k // 8) // 2 for k in range(64)]]
        self.units = (-(-width // (8 * self.most[0])), -(-height // (8 * self.most[1])))
        self.blocks = []
        for n, (sh, sv) in enumerate(sampling):
            fx, fy = self.most[0] // sh, self.most[1] // sv
            rows = {}
            for by in range(self.units[1] * sv):
                for bx in range(self.units[0] * sh):
                    square = []
                    for y in range(8):
                        for x in range(8):
                            near = [self.part(colour, n, min((bx * 8 + x) * fx + i, width - 1), min((by * 8 + y) * fy + j, height - 1)) for j in range(fy) for i in range(fx)]
                            square.append(sum(near) / len(near) - 128)
                    half = [[sum(square[y * 8 + x] * COS[x][u] for x in range(8)) for u in range(8)] for y in range(8)]
                    q = self.quant[n > 0]
                    rows[by, bx] = [round(sum(half[y][u] * COS[y][v] for y in range(8)) / q[v * 8 + u]) for v in range(8) for u in range(8)]
            self.blocks.append(rows)

    @staticmethod
    def part(colour, n, x, y):
        r, g, b = colour(x, y)[0]
        return (0.299 * r + 0.587 * g + 0.114 * b, 128 - 0.168736 * r - 0.331264 * g + 0.5 * b, 128 + 0.5 * r - 0.418688 * g - 0.081312 * b)[n]

    def pixels(self):
        """What a reader must get: the squares worked out again, the smaller parts made larger with straight lines
        from the middle of one pixel to the next (T.871, 9: that is where they lie)."""
        planes = []
        for n, rows in enumerate(self.blocks):
            q, plane = self.quant[n > 0], {}
            for (by, bx), block in rows.items():
                half = [[sum(block[v * 8 + u] * q[v * 8 + u] * COS[y][v] for v in range(8)) for u in range(8)] for y in range(8)]
                for y in range(8):
                    for x in range(8):
                        plane[by * 8 + y, bx * 8 + x] = min(max(sum(half[y][u] * COS[x][u] for u in range(8)) + 128, 0), 255)
            planes.append(plane)
        def sample(n, x, y):
            across, down = ([(place + 0.5) * s / most - 0.5, -(-size * s // most) - 1] for place, s, most, size in zip((x, y), self.sampling[n], self.most, (self.width, self.height)))
            u, v = (min(max(at, 0), last) for at, last in (across, down))
            a, b = int(u), int(v)
            c, d = min(a + 1, across[1]), min(b + 1, down[1])
            p = planes[n]
            return (p[b, a] * (1 - u + a) + p[b, c] * (u - a)) * (1 - v + b) + (p[d, a] * (1 - u + a) + p[d, c] * (u - a)) * (v - b)
        out = []
        for y in range(self.height):
            for x in range(self.width):
                v = [sample(n, x, y) for n in range(len(self.sampling))]
                if len(v) == 1:
                    v += [128, 128]
                l, b, r = v[0], v[1] - 128, v[2] - 128
                out.append(tuple(min(max(c, 0), 255) for c in (l + 1.402 * r, l - 0.344136 * b - 0.714136 * r, l + 1.772 * b)))
        return out

    # bits
    def put(self, value, count):
        self.bits = self.bits << count | (value & ((1 << count) - 1))
        self.count += count
        while self.count >= 8:
            v = self.bits >> (self.count - 8) & 255
            self.out += bytes([v, 0]) if v == 255 else bytes([v])
            self.count -= 8
            self.bits &= (1 << self.count) - 1

    def flush(self):
        if self.count:
            self.put((1 << (8 - self.count)) - 1, 8 - self.count)

    def code(self, symbol):  # 200 symbols with 8 bits, the others with 16
        self.put(symbol, 8) if symbol < 200 else self.put(200 * 256 + symbol - 200, 16)

    def number(self, v):
        size = abs(v).bit_length()
        return size, (v if v >= 0 else v + (1 << size) - 1)

    def segment(self, name, data):
        self.out += struct.pack(">BBH", 255, name, len(data) + 2) + data

    def scan(self, parts, first, last, high, low):
        """Coefficients first to last of these parts, from bit "low" up; high: they are there down to that bit already."""
        self.segment(0xDA, bytes([len(parts)]) + b"".join(bytes([n + 1, 0]) for n in parts) + bytes([first, last, high << 4 | low]))
        self.bits = self.count = 0
        self.before = [0] * 3
        self.run, self.waiting = 0, []
        if len(parts) > 1:
            units = [[(n, my * sv + j, mx * sh + i) for n in parts for sh, sv in [self.sampling[n]] for j in range(sv) for i in range(sh)]
                     for my in range(self.units[1]) for mx in range(self.units[0])]
        else:  # alone: only the squares that are really there
            sh, sv = self.sampling[parts[0]]
            wide, high_ = -(-self.width * sh // (8 * self.most[0])), -(-self.height * sv // (8 * self.most[1]))
            units = [[(parts[0], y, x)] for y in range(high_) for x in range(wide)]
        for k, unit in enumerate(units):
            if self.restart and k and k % self.restart == 0:
                self.end_run()
                self.flush()
                self.out += bytes([255, 0xD0 + (k // self.restart - 1) % 8])
                self.before = [0] * 3
            for n, y, x in unit:
                block = [self.blocks[n][y, x][ZIGZAG[j]] for j in range(64)]
                if first == 0 and high:
                    self.put(block[0] >> low, 1)
                elif first == 0:
                    v = block[0] >> low
                    size, bits = self.number(v - self.before[n])
                    self.before[n] = v
                    self.code(size)
                    self.put(bits, size)
                if last and not high:
                    self.more(block, max(first, 1), last, low)
                elif last:
                    self.refine(block, first, last, low)
        self.end_run()
        self.flush()

    def end_run(self):  # so many squares have nothing more
        if self.run:
            size = self.run.bit_length() - 1
            self.code(size << 4)
            self.put(self.run, size)
        self.run = 0
        for b in self.waiting:
            self.put(b, 1)
        self.waiting = []

    def more(self, block, first, last, low):
        zeros = 0
        for k in range(first, last + 1):
            v = int(math.copysign(abs(block[k]) >> low, block[k]))
            if not v:
                zeros += 1
                continue
            self.end_run()
            while zeros > 15:
                self.code(0xF0)
                zeros -= 16
            size, bits = self.number(v)
            self.code(zeros << 4 | size)
            self.put(bits, size)
            zeros = 0
        if zeros and self.progressive:
            self.run += 1
            if self.run == 0x7FFF:
                self.end_run()
        elif zeros:
            self.code(0)

    def refine(self, block, first, last, low):
        size = [abs(block[k]) >> low for k in range(64)]
        final = max([k for k in range(first, last + 1) if size[k] == 1], default=0)
        zeros, own = 0, []
        for k in range(first, last + 1):
            if not size[k]:
                zeros += 1
                continue
            while zeros > 15 and k <= final:
                self.end_run()
                self.code(0xF0)
                zeros -= 16
                for b in own:
                    self.put(b, 1)
                own = []
            if size[k] > 1:
                own.append(size[k] & 1)
                continue
            self.end_run()
            self.code(zeros << 4 | 1)
            self.put(block[k] > 0, 1)
            for b in own:
                self.put(b, 1)
            own, zeros = [], 0
        if zeros or own:
            self.run += 1
            self.waiting += own
            if self.run == 0x7FFF or len(self.waiting) > 900:
                self.end_run()

    def file(self):
        self.out = bytearray(b"\xff\xd8")
        self.segment(0xE0, b"JFIF\0\1\1\0\0\1\0\1\0\0")
        for n in (0, 1):
            self.segment(0xDB, bytes([n]) + bytes(self.quant[n][ZIGZAG[k]] for k in range(64)))
        frame = struct.pack(">BHHB", 8, self.height, self.width, len(self.sampling))
        self.segment(0xC2 if self.progressive else 0xC0, frame + b"".join(bytes([n + 1, h << 4 | v, n > 0]) for n, (h, v) in enumerate(self.sampling)))
        counts = bytes([0] * 7 + [200] + [0] * 7 + [56])
        self.segment(0xC4, b"\x00" + counts + bytes(range(256)))
        self.segment(0xC4, b"\x10" + counts + bytes(range(256)))
        if self.restart:
            self.segment(0xDD, struct.pack(">H", self.restart))
        every = list(range(len(self.sampling)))
        if not self.progressive:
            self.scan(every, 0, 63, 0, 0)
        else:
            self.scan(every, 0, 0, 0, 1)
            for n in every:
                self.scan([n], 1, 5, 0, 2)
                self.scan([n], 6, 63, 0, 2)
            for n in every:
                self.scan([n], 1, 63, 2, 1)
            self.scan(every, 0, 0, 1, 0)
            for n in every:
                self.scan([n], 1, 63, 1, 0)
        return bytes(self.out + b"\xff\xd9")


if __name__ == "__main__":
    unittest.main()
