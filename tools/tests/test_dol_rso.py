# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/dol.py with every one of the 18 header slots in use, and for tools/rso.py's
choice of data sections from a MEM2 dump (a section ending exactly at the dump's end is kept,
one byte past it is not), for each sanity limit of the DOL header reader (just inside and just
outside), and for the FNV-1a 64 hash against its published values. Made-up files only;
rso.py's analysis and recipe entry are stubbed.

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
import zlib
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('RECOMP_GAME', 'brawl')   # (analyze, imported by rso, may need a game)
from dol import Dol, embedded_dol, parse_sections   # noqa: E402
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


def raw_header(slots, length):
    """A DOL image of `length` bytes whose header lists slots [(slot, offset, address, size)]
    (the bytes behind the header are zeros)."""
    offs, addrs, sizes = [0] * 18, [0] * 18, [0] * 18
    for i, off, addr, size in slots:
        offs[i], addrs[i], sizes[i] = off, addr, size
    head = struct.pack('>18I18I18I', *offs, *addrs, *sizes)
    return (head + b'\0' * max(0, length - len(head)))[:length]


class HeaderLimitsTest(unittest.TestCase):
    """Each sanity limit of parse_sections, one case just inside it and one just outside."""

    TEXT = 0x80003100

    def ok(self, *slots, length=0x200):
        self.assertIsNotNone(parse_sections(raw_header(list(slots), length)), slots)

    def bad(self, *slots, length=0x200):
        self.assertIsNone(parse_sections(raw_header(list(slots), length)), slots)

    def test_file_shorter_than_the_header(self):
        # (0xD8 bytes already hold the three tables: the limit is what turns a short file into None)
        self.assertIsNone(parse_sections(b'\0' * 0x80))
        self.assertIsNone(parse_sections(b'\0' * 0xFF))
        self.ok((0, 0x100, self.TEXT, 4), length=0x104)

    def test_section_data_must_start_behind_the_header(self):
        self.ok((0, 0x100, self.TEXT, 4))
        self.bad((0, 0xFC, self.TEXT, 4))

    def test_section_data_must_lie_inside_the_file(self):
        self.ok((0, 0x1FC, self.TEXT, 4), length=0x200)      # ends exactly at the end
        self.bad((0, 0x1FD, self.TEXT, 4), length=0x200)     # one byte past it
        self.ok((0, 0x100, self.TEXT, 0x100), length=0x200)
        self.bad((0, 0x100, self.TEXT, 0x101), length=0x200)

    def test_address_must_be_word_aligned(self):
        self.ok((0, 0x100, self.TEXT + 4, 4))
        for low in (1, 2, 3):
            self.bad((0, 0x100, self.TEXT + low, 4))
        self.bad((0, 0x100, self.TEXT, 4), (7, 0x104, 0x80100002, 4))      # a data slot too

    def test_section_must_end_inside_the_address_space(self):
        self.ok((0, 0x100, 0xFFFFFFFC, 4))                   # ends exactly at 2^32
        self.bad((0, 0x100, 0xFFFFFFFC, 8))
        self.bad((0, 0x100, 0xFFFFFFF8, 0x10), length=0x300)

    def test_a_text_section_is_required(self):
        self.bad((7, 0x100, 0x80100000, 4))                  # data only
        self.ok((6, 0x100, self.TEXT, 4))                    # any of the seven text slots
        self.ok((6, 0x100, self.TEXT, 4), (7, 0x104, 0x80100000, 4))
        self.bad(length=0x200)                               # nothing at all

    def test_sections_may_touch_but_not_overlap(self):
        self.ok((0, 0x100, self.TEXT, 8), (1, 0x108, self.TEXT + 8, 8))
        self.bad((0, 0x100, self.TEXT, 8), (1, 0x108, self.TEXT + 4, 8))
        # (found by address order, whatever order the slots are in)
        self.ok((3, 0x100, self.TEXT + 8, 8), (1, 0x108, self.TEXT, 8))
        self.bad((3, 0x100, self.TEXT + 4, 8), (1, 0x108, self.TEXT, 8))

    def test_empty_slots_are_ignored_whatever_they_hold(self):
        # a slot of size 0 with nonsense offset and address is no section
        got = parse_sections(raw_header([(0, 0x100, self.TEXT, 4), (8, 0x5, 0x80000001, 0)], 0x200))
        self.assertEqual([(k, i) for k, i, *_ in got], [('text', 0)])


def zlib_dol_blob(inner, csize_delta=0, usize_delta=0):
    """What embedded_dol reads: compressed size, full size, zlib stream."""
    stream = zlib.compress(inner)
    return struct.pack('>II', len(stream) + csize_delta, len(inner) + usize_delta) + stream


class EmbeddedLimitsTest(unittest.TestCase):
    """embedded_dol: the program's sections must lie in [0x10000000, 0x80000000); the packed
    form's sizes must be the stream's."""

    def inner(self, addr, size=4):
        return raw_header([(0, 0x100, addr, size)], 0x100 + size)

    def test_sections_must_end_at_or_below_0x80000000(self):
        for addr, size in ((0x7FFFFFFC, 4), (0x7FFFFFF8, 8), (0x10000000, 4)):
            blob = self.inner(addr, size)
            self.assertEqual(embedded_dol(blob), (blob, False), hex(addr))
        for addr, size in ((0x80000000, 4), (0x7FFFFFFC, 8), (0x7FFFFFF8, 0x10)):
            self.assertIsNone(embedded_dol(self.inner(addr, size)), hex(addr))

    def test_sections_must_start_at_or_above_0x10000000(self):
        self.assertIsNone(embedded_dol(self.inner(0x0FFFFFFC)))
        self.assertIsNone(embedded_dol(self.inner(0x00004000)))

    def test_every_section_is_judged(self):
        blob = raw_header([(0, 0x100, 0x20000000, 4), (7, 0x104, 0x80100000, 4)], 0x108)
        self.assertIsNone(embedded_dol(blob))

    def test_packed_program_with_its_exact_sizes(self):
        inner = self.inner(0x20000000)
        self.assertEqual(embedded_dol(zlib_dol_blob(inner)), (inner, True))

    def test_packed_program_with_wrong_sizes_is_refused(self):
        inner = self.inner(0x20000000)
        self.assertIsNone(embedded_dol(zlib_dol_blob(inner, usize_delta=1)))
        self.assertIsNone(embedded_dol(zlib_dol_blob(inner, usize_delta=-1)))
        self.assertIsNone(embedded_dol(zlib_dol_blob(inner, csize_delta=1)))   # beyond the data
        # a compressed size short of the stream cuts the stream: not decodable
        self.assertIsNone(embedded_dol(zlib_dol_blob(inner, csize_delta=-1)))

    def test_packed_program_below_the_address_floor_is_refused(self):
        self.assertIsNone(embedded_dol(zlib_dol_blob(self.inner(0x0FFFFFFC))))


class Fnv1aTest(unittest.TestCase):
    """fnv1a64 against the published FNV-1a 64-bit test values."""

    def test_published_values(self):
        self.assertEqual(rso.fnv1a64(b''), 0xCBF29CE484222325)
        self.assertEqual(rso.fnv1a64(b'a'), 0xAF63DC4C8601EC8C)
        self.assertEqual(rso.fnv1a64(b'foobar'), 0x85944171F73967E8)

    def test_accepts_bytes_like_values(self):
        self.assertEqual(rso.fnv1a64(bytearray(b'foobar')), 0x85944171F73967E8)
        self.assertEqual(rso.fnv1a64(memoryview(b'a')), 0xAF63DC4C8601EC8C)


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


seen_images = []
seen_seeds = []   # the seed list of each call, as find_functions got it


def fake_find_functions(image, seeds=(), log=None):
    seen_images.append(image)
    seen_seeds.append(list(seeds))
    return None, []


class RsoDumpEndTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.module = make_module()
        with open(os.path.join(self.dir, 'home.rso'), 'wb') as fp:
            fp.write(self.module)
        del seen_images[:]
        del seen_seeds[:]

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
                mock.patch.multiple(rso, find_functions=fake_find_functions, print_recipe_entry=mock.DEFAULT), \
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
        img = seen_images[0]
        # the one seed is the module's first code address (rso.py passes [code_memory_address])
        self.assertEqual(seen_seeds, [[info['text']]])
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
