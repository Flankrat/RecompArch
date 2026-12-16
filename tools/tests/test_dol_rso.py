"""Tests for tools/dol.py with every one of the 18 header slots in use, and for tools/rso.py's
choice of data sections from a MEM2 dump (a section ending exactly at the dump's end is kept,
one byte past it is not). Made-up files only; rso.py's analysis and recipe entry are stubbed.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import contextlib
import io
import json
import os
import shutil
import struct
import sys
import tempfile
import types
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # (analyze, imported by rso, may need a game)
from dol import Dol, parse_sections   # noqa: E402
import rso                            # noqa: E402


def make_dol(sections, bss=(0, 0), entry=0):
    """A DOL with sections [(slot, address, bytes)] (slot 0-6 text, 7-17 data)."""
    offs, addrs, sizes = [0] * 18, [0] * 18, [0] * 18
    body = b''
    for i, addr, data in sections:
        offs[i] = 0x100 + len(body)
        addrs[i] = addr
        sizes[i] = len(data)
        body += data
    head = struct.pack('>18I18I18I3I', *offs, *addrs, *sizes, bss[0], bss[1], entry)
    return head + b'\0' * (0x100 - len(head)) + body


class AllSlotsTest(unittest.TestCase):
    """B3, B5-B9: 18 slots, 0-6 text and 7-17 data."""

    def setUp(self):
        # slot i at 0x80100000 + i * 0x1000, 32 bytes of words (slot << 24) | k
        self.secs = [(i, 0x80100000 + i * 0x1000, struct.pack('>8I', *((i << 24) | k for k in range(8))))
                     for i in range(18)]
        self.raw = make_dol(self.secs, bss=(0x80200000, 0x400), entry=0x80100000)
        self.d = Dol(self.raw)

    def test_every_slot_is_a_section(self):
        self.assertEqual([s.index for s in self.d.sections], list(range(18)))
        self.assertEqual([s.index for s in self.d.text], list(range(7)))
        self.assertEqual([s.index for s in self.d.data], list(range(7, 18)))
        for s, (i, addr, data) in zip(self.d.sections, self.secs):
            self.assertEqual((s.addr, s.size, s.end, s.data), (addr, 32, addr + 32, data))
            self.assertEqual(self.raw[s.offset:s.offset + s.size], data)
            self.assertFalse(s.embedded)
            self.assertFalse(s.container)
        self.assertEqual((self.d.bss_addr, self.d.bss_size, self.d.entry), (0x80200000, 0x400, 0x80100000))

    def test_text_data_boundary(self):
        last_text, first_data = 0x80100000 + 6 * 0x1000, 0x80100000 + 7 * 0x1000
        self.assertEqual(self.d.section_at(last_text).kind, 'text')
        self.assertTrue(self.d.is_text(last_text + 0x1C))
        self.assertEqual(self.d.section_at(first_data).kind, 'data')
        self.assertFalse(self.d.is_text(first_data))
        self.assertEqual(self.d.read32(last_text + 4), (6 << 24) | 1)
        self.assertEqual(self.d.read32(first_data + 4), (7 << 24) | 1)

    def test_slot_17(self):
        s17 = 0x80100000 + 17 * 0x1000
        self.assertEqual(self.d.section_at(s17).index, 17)
        self.assertEqual(self.d.read32(s17 + 0x1C), (17 << 24) | 7)
        self.assertIsNone(self.d.read32(s17 + 0x20))   # just past it
        self.assertFalse(self.d.is_text(s17))
        self.assertEqual(self.d.words(self.d.sections[17]), tuple((17 << 24) | k for k in range(8)))

    def test_parse_sections_lists_all(self):
        got = parse_sections(self.raw)
        self.assertEqual([(k, i) for k, i, *_ in got], [('text' if i < 7 else 'data', i) for i in range(18)])
        self.assertEqual(got[17][2:], (self.d.sections[17].offset, 0x80100000 + 17 * 0x1000, 32))


# ------------------------------------------------------------------ rso.py main()

TEXT_OFF, TEXT_SIZE = 0x100, 0x2900     # text: section 1 (long enough for the probe at +0x2800)
DATA_OFF, DATA_SIZE = TEXT_OFF + TEXT_SIZE, 0x40   # data: section 2, the last bytes of the file
RODATA_OFF, RODATA_SIZE = 0x80, 0x20    # section 3, before the text
LOAD_AT = 0x1000                         # where the module sits in the dump


def make_module():
    """A .rso: section table at 0x40 (count 5 at byte 8), sections 0 (empty), 1 text, 2 data,
    3 read-only data, 4 a bss (no file contents); every text word different."""
    m = bytearray(DATA_OFF + DATA_SIZE)
    struct.pack_into('>II', m, 8, 5, 0x40)
    for k, (off, size) in enumerate([(0, 0), (TEXT_OFF, TEXT_SIZE), (DATA_OFF, DATA_SIZE),
                                     (RODATA_OFF, RODATA_SIZE), (0, 0x100)]):
        struct.pack_into('>II', m, 0x40 + 8 * k, off, size)
    for k in range(TEXT_SIZE // 4):
        struct.pack_into('>I', m, TEXT_OFF + 4 * k, 0x60000000 | (k + 1))
    for k in range(DATA_SIZE):
        m[DATA_OFF + k] = 0xA0 | (k & 15)
    return bytes(m)


class FakeAnalyzer:
    seen = []

    def __init__(self, image, starts):
        FakeAnalyzer.seen.append(image)
        self.starts = set(starts)

    def run(self):
        return []


class RsoDumpEndTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.module = make_module()
        with open(os.path.join(self.dir, 'home.rso'), 'wb') as fp:
            fp.write(self.module)
        FakeAnalyzer.seen = []

    def run_main(self, dump):
        with open(os.path.join(self.dir, 'mem2_dump.bin'), 'wb') as fp:
            fp.write(dump)
        d = self.dir
        region = types.SimpleNamespace(game_id='RXXE01', rso=lambda: os.path.join(d, 'home.rso'),
                                       dump=lambda name: os.path.join(d, name),
                                       out=lambda *n: os.path.join(d, 'out', *n))
        fake_regions = types.ModuleType('regions')
        fake_regions.by_id = lambda gid: region
        with mock.patch.dict(sys.modules, {'regions': fake_regions}), \
                mock.patch.multiple(rso, Analyzer=FakeAnalyzer, data_code_pointers=lambda an, t: set(),
                                    cross_targets=lambda an, f: set(), print_recipe_entry=mock.DEFAULT), \
                mock.patch.object(sys, 'argv', ['rso.py', 'RXXE01']), \
                contextlib.redirect_stdout(io.StringIO()):
            rso.main()
        with open(os.path.join(d, 'out', 'rso_info.json')) as fp:
            return json.load(fp)

    def test_data_ending_at_the_dump_end_is_kept(self):
        dump = b'\0' * LOAD_AT + self.module   # the module's last byte is the dump's last byte
        base = rso.DUMP_BASE + LOAD_AT
        self.assertEqual(base + DATA_OFF + DATA_SIZE - rso.DUMP_BASE, len(dump))
        info = self.run_main(dump)
        self.assertEqual(info['text'], base + TEXT_OFF)
        self.assertEqual(info['size'], TEXT_SIZE)
        self.assertEqual(info['data'], [[base + DATA_OFF, DATA_SIZE], [base + RODATA_OFF, RODATA_SIZE]])
        self.assertEqual(info['hash'], rso.fnv1a64(self.module[TEXT_OFF:TEXT_OFF + TEXT_SIZE]))
        img = FakeAnalyzer.seen[0]
        self.assertEqual(img.data[0].data, self.module[DATA_OFF:])
        self.assertEqual([s.index for s in img.data], [2, 3])

    def test_data_one_byte_past_the_dump_end_is_left_out(self):
        dump = b'\0' * LOAD_AT + self.module[:-1]
        info = self.run_main(dump)
        base = rso.DUMP_BASE + LOAD_AT
        self.assertEqual(info['data'], [[base + RODATA_OFF, RODATA_SIZE]])
        with open(os.path.join(self.dir, 'out', 'rso_image.bin'), 'rb') as fp:
            self.assertEqual(fp.read(), self.module[TEXT_OFF:TEXT_OFF + TEXT_SIZE])


if __name__ == '__main__':
    unittest.main()
