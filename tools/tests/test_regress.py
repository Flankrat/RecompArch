# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for tools/regress.py: its BMP reading/writing, the picture comparison, and whole runs
against a stand-in program (a small Python script that writes the shots a real run would).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import json
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import regress   # noqa: E402


def solid(w, h, rgb):
    return [bytes(rgb) * w for _ in range(h)]


# The stand-in program: for --tas it writes <--tas-out>/shots/a.bmp and b.bmp, for --fifo-play
# shot_0001.bmp and shot_0002.bmp in its working folder; the colour of b / shot_0002 comes from
# the file named by REGRESS_FAKE_COLOR (so a test can change "the renderer" between runs), and
# REGRESS_FAKE_EXIT makes it exit with that code
FAKE = r'''#!/usr/bin/env python3
import os, sys
sys.path.insert(0, {tools!r})
import regress
args = sys.argv[1:]
color = tuple(int(v) for v in open(os.environ["REGRESS_FAKE_COLOR"]).read().split())
if "--tas" in args:
    out = os.path.join(args[args.index("--tas-out") + 1], "shots")
    os.makedirs(out, exist_ok=True)
    names = ["a.bmp", "b.bmp"]
else:
    out = os.getcwd()
    names = ["shot_0001.bmp", "shot_0002.bmp"]
regress.write_bmp(os.path.join(out, names[0]), 8, 4, [bytes((10, 20, 30)) * 8] * 4)
rows = [bytes((10, 20, 30)) * 8] * 4
rows[1] = bytes(color) + bytes((10, 20, 30)) * 7          # one pixel of row 1 is the colour
regress.write_bmp(os.path.join(out, names[1]), 8, 4, rows)
sys.exit(int(os.environ.get("REGRESS_FAKE_EXIT", "0")))
'''


class BmpTest(unittest.TestCase):
    def test_round_trip(self):
        # odd width: rows are padded to 4 bytes in the file
        rows = [bytes((x, y, x ^ y)) for y in range(3) for x in range(5)]
        rows = [b"".join(rows[y * 5:(y + 1) * 5]) for y in range(3)]
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "x.bmp"
            regress.write_bmp(p, 5, 3, rows)
            self.assertEqual(regress.read_bmp(p), (5, 3, rows))

    def test_reads_32_bit_top_down(self):
        # 2x2, 32-bit B, G, R, A, height -2 (top-down), as other tools write them
        pix = [(1, 2, 3), (4, 5, 6), (7, 8, 9), (10, 11, 12)]
        body = b"".join(bytes((b, g, r, 255)) for r, g, b in pix)
        data = b"BM" + struct.pack("<IHHI", 54 + len(body), 0, 0, 54) + \
            struct.pack("<IiiHHIIiiII", 40, 2, -2, 1, 32, 0, len(body), 0, 0, 0, 0) + body
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "x.bmp"
            p.write_bytes(data)
            w, h, rows = regress.read_bmp(p)
            self.assertEqual((w, h), (2, 2))
            self.assertEqual(rows[0], bytes((1, 2, 3, 4, 5, 6)))
            self.assertEqual(rows[1], bytes((7, 8, 9, 10, 11, 12)))

    def test_compare(self):
        with tempfile.TemporaryDirectory() as d:
            a, b, diff = Path(d) / "a.bmp", Path(d) / "b.bmp", Path(d) / "diff.bmp"
            regress.write_bmp(a, 4, 4, solid(4, 4, (100, 100, 100)))
            rows = solid(4, 4, (100, 100, 100))
            rows[2] = bytes((100, 100, 100)) * 3 + bytes((200, 100, 100))   # one changed pixel
            rows[0] = bytes((104, 100, 100)) + bytes((100, 100, 100)) * 3   # one within the threshold
            regress.write_bmp(b, 4, 4, rows)
            c = regress.compare(a, b, diff)
            self.assertEqual((c["changed"], c["total"], c["max_delta"], c["same_size"]), (1, 16, 100, True))
            _, _, drows = regress.read_bmp(diff)
            self.assertEqual(drows[2][9:12], b"\xff\x00\x00")    # the changed pixel is red
            self.assertEqual(drows[1][0:3], bytes((33, 33, 33)))  # the rest darkened
            self.assertEqual(regress.compare(a, a)["changed"], 0)

    def test_compare_size_change(self):
        with tempfile.TemporaryDirectory() as d:
            a, b = Path(d) / "a.bmp", Path(d) / "b.bmp"
            regress.write_bmp(a, 4, 4, solid(4, 4, (0, 0, 0)))
            regress.write_bmp(b, 2, 2, solid(2, 2, (0, 0, 0)))
            c = regress.compare(a, b)
            self.assertFalse(c["same_size"])
            self.assertEqual(c["size"], "4x4 -> 2x2")


@unittest.skipIf(os.name == "nt", "the stand-in program is a #! script")
class RunTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.d = Path(self.dir.name)
        self.exe = self.d / "fake_program"
        self.exe.write_text(FAKE.format(tools=os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
        self.exe.chmod(0o755)
        self.color = self.d / "color.txt"
        self.set_color(10, 20, 30)
        os.environ["REGRESS_FAKE_COLOR"] = str(self.color)
        os.environ.pop("REGRESS_FAKE_EXIT", None)
        (self.d / "game").mkdir()
        (self.d / "x.tas").write_text("shot a\n")
        self.work = self.d / "work"

    def tearDown(self):
        self.dir.cleanup()

    def set_color(self, r, g, b):
        self.color.write_text(f"{r} {g} {b}")

    def tas(self, *more):
        return regress.main(["tas", "--exe", str(self.exe), "--data", str(self.d / "game"), "--script",
                             str(self.d / "x.tas"), "--work", str(self.work), "--seconds", "60"] + list(more))

    def test_tas_baseline_then_same_then_changed(self):
        self.assertEqual(self.tas(), 0)                     # first run: the baseline
        base = self.work / "x" / "baseline"
        self.assertEqual(sorted(p.name for p in base.iterdir()), ["a.bmp", "b.bmp"])
        self.assertEqual(self.tas(), 0)                     # same pictures: pass
        self.set_color(250, 20, 30)                         # one pixel of 32 changes (3.1 %)
        self.assertEqual(self.tas(), 1)
        report = (self.work / "x" / "report.html").read_text()
        self.assertIn("b.bmp: fail", report)
        self.assertIn("a.bmp: same", report)
        self.assertEqual(self.tas("--tolerance", "5"), 0)   # within a 5 % tolerance
        self.assertEqual(self.tas("--update"), 0)           # the change is now the baseline
        self.assertEqual(self.tas(), 0)
        self.assertTrue((self.work / "report.html").exists())

    def test_old_runs_moved_not_deleted(self):
        for _ in range(4):
            self.tas("--keep", "2")
        runs = self.work / "x" / "runs"
        kept = [p for p in runs.iterdir() if p.is_dir() and p.name != "old"]
        self.assertEqual(len(kept), 2)
        self.assertEqual(len(list((runs / "old").iterdir())), 2)

    def test_program_fails(self):
        os.environ["REGRESS_FAKE_EXIT"] = "3"
        # pictures came, so they are still compared (a baseline here), and the reason is kept
        self.assertEqual(self.tas(), 0)
        os.environ["REGRESS_FAKE_EXIT"] = "0"
        self.assertEqual(regress.main(["tas", "--exe", str(self.d / "missing"), "--data", "x",
                                       "--script", "y", "--work", str(self.work)]), 2)

    def test_fifo_folder_and_suite(self):
        rec = self.d / "rec"
        rec.mkdir()
        (rec / "one.rafifo").write_bytes(b"")
        (rec / "two.rafifo").write_bytes(b"")
        self.assertEqual(regress.main(["fifo", "--exe", str(self.exe), "--rec", str(rec), "--work", str(self.work)]), 0)
        self.assertTrue((self.work / "fifo_one" / "baseline" / "shot_0002.bmp").exists())
        self.assertTrue((self.work / "fifo_two" / "baseline" / "shot_0001.bmp").exists())
        # a FIFO test's default tolerance is 0: one pixel fails it
        self.set_color(10, 20, 31 + 10)
        suite = self.d / "suite.json"
        suite.write_text(json.dumps({"exe": "fake_program", "tests": [
            {"kind": "fifo", "rec": "rec"},
            {"kind": "tas", "name": "x", "data": "game", "script": "x.tas"}]}))
        self.assertEqual(regress.main(["suite", str(suite), "--work", str(self.work)]), 1)
        page = (self.work / "report.html").read_text()
        self.assertIn("fifo_one", page)
        self.assertIn("x/report.html", page)


if __name__ == "__main__":
    unittest.main()
