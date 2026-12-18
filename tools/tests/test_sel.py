# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for tools/sel.py on .sel files built here (no game data): the section table, the export
table (names, values, section numbers), the order the exports come back in (the order of the
export table on disk, whatever the values or the placing of the names are), the failure of a
name without its terminating NUL, and the command-line printout.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import contextlib
import io
import os
import shutil
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import sel   # noqa: E402

SEC_TABLE = 0x60      # where the section table sits in the made-up files
EXP_TABLE = 0x100     # where the export table sits


def make_sel(exports, sections=((0x1000, 0x100), (0x2000, 0x200), (0x3000, 0x300)), name_order=None,
             terminate=True):
    """A .sel image. exports: [(name, value, section number)] in the order of the export table.
    name_order: the order the names are stored in (a list of indexes into exports; default the
    table's own), so the name offsets need not rise along the table. terminate: False leaves the
    NUL off the last stored name and ends the file there."""
    names_off = EXP_TABLE + 16 * len(exports)
    order = list(range(len(exports))) if name_order is None else list(name_order)
    pool = bytearray()
    rel = {}
    for k in order:
        rel[k] = len(pool)
        pool += exports[k][0].encode('utf-8') + b'\0'
    if not terminate:
        pool = pool[:-1]
    buf = bytearray(names_off + len(pool))
    struct.pack_into('>8I', buf, 0, 0, 0, len(sections), SEC_TABLE, 0, 0, 0, 0)
    struct.pack_into('>3I', buf, 0x40, EXP_TABLE, 16 * len(exports), names_off)
    for i, (off, size) in enumerate(sections):
        struct.pack_into('>2I', buf, SEC_TABLE + 8 * i, off, size)
    for i, (_, value, section) in enumerate(exports):
        struct.pack_into('>4I', buf, EXP_TABLE + 16 * i, rel[i], value, section, 0xDEADBEEF)
    buf[names_off:] = pool
    return bytes(buf)


class SelTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)

    def write(self, data, name='x.sel'):
        path = os.path.join(self.dir, name)
        with open(path, 'wb') as fp:
            fp.write(data)
        return path

    def test_sections_in_table_order(self):
        secs = ((0x10, 0x20), (0, 0), (0xFFFFFFF0, 0x10), (0x400, 0x8))
        sections, symbols = sel.parse_sel(self.write(make_sel([('a', 1, 1)], sections=secs)))
        self.assertEqual([tuple(s) for s in sections], list(secs))
        self.assertEqual(symbols, [('a', 1, 1)])

    def test_exports_names_values_and_section_numbers(self):
        exports = [('main', 0x0, 1), ('OSReport', 0x1C0, 1), ('table_data', 0x8000, 2),
                   ('far', 0xFFFFFFFC, 7), ('caf\u00e9', 0x44, 3), ('', 0x10, 0)]
        _, symbols = sel.parse_sel(self.write(make_sel(exports)))
        self.assertEqual(symbols, exports)
        self.assertEqual([type(v) for _, v, _ in symbols], [int] * len(exports))

    def test_no_exports(self):
        sections, symbols = sel.parse_sel(self.write(make_sel([])))
        self.assertEqual(len(sections), 3)
        self.assertEqual(symbols, [])

    def test_exports_stored_out_of_order_come_back_in_table_order(self):
        # values fall along the table, the names sit in the file in the reverse of the table's
        # order, and the section numbers are mixed: nothing is sorted on the way out
        exports = [('late', 0x9000, 2), ('early', 0x0010, 1), ('middle', 0x4000, 1), ('mid2', 0x4000, 2),
                   ('first_in_pool', 0x0020, 3)]
        path = self.write(make_sel(exports, name_order=[4, 3, 2, 1, 0]))
        _, symbols = sel.parse_sel(path)
        self.assertEqual(symbols, exports)
        self.assertEqual([n for n, _, _ in symbols], ['late', 'early', 'middle', 'mid2', 'first_in_pool'])
        self.assertNotEqual([v for _, v, _ in symbols], sorted(v for _, v, _ in symbols))
        # names stored in a shuffled order still go with their own entries
        path = self.write(make_sel(exports, name_order=[2, 0, 4, 1, 3]), 'y.sel')
        self.assertEqual(sel.parse_sel(path)[1], exports)

    def test_name_without_a_terminator_fails(self):
        path = self.write(make_sel([('abc', 1, 1)], terminate=False))
        with self.assertRaises(ValueError):
            sel.parse_sel(path)

    def run_main(self, argv):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = sel.main(argv)
        return code, out.getvalue(), err.getvalue()

    def test_command_line_prints_one_line_per_export_in_table_order(self):
        exports = [('zeta', 0x8000, 12), ('alpha', 0x10, 1), ('Mid', 0xFFFFFFFC, 2)]
        code, out, err = self.run_main([self.write(make_sel(exports))])
        self.assertEqual(code, 0)
        self.assertEqual(out, '00008000 sec12 zeta\n'
                              '00000010 sec 1 alpha\n'
                              'fffffffc sec 2 Mid\n')
        self.assertEqual(err, '')

    def test_command_line_help_and_wrong_argument_count(self):
        code, out, _ = self.run_main(['--help'])
        self.assertEqual((code, out), (0, sel.__doc__ + '\n'))
        code, out, err = self.run_main([])
        self.assertEqual((code, out, err), (2, '', sel.__doc__ + '\n'))
        code, _, _ = self.run_main(['a.sel', 'b.sel'])
        self.assertEqual(code, 2)


if __name__ == '__main__':
    unittest.main()
