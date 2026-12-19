# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/sigdb.py: Dolphin's DSY checksum, the .dsy and name-list readers, and naming."""
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest

BASE = 0x80004000          # where the test DOL's code is loaded
TOOLS = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
if TOOLS not in sys.path:
    sys.path.append(TOOLS)
import sigdb   # noqa: E402  (tools/ is not a package)


def make_dol(words, addr=BASE):
    """A DOL with one text section holding words at addr."""
    body = struct.pack(f'>{len(words)}I', *words)
    head = bytearray(0x100)
    struct.pack_into('>I', head, 0, 0x100)             # text 0 file offset
    struct.pack_into('>I', head, 72, addr)             # text 0 address
    struct.pack_into('>I', head, 144, len(body))       # text 0 size
    return bytes(head) + body


def dsy(entries):
    out = struct.pack('<I', len(entries))
    for s, size, name in entries:
        out += struct.pack('<II', s, size) + name.encode().ljust(128, b'\0')
    return out


class Checksum(unittest.TestCase):
    def test_values(self):
        # blr: primary 19, extended bits 0x020 kept
        self.assertEqual(sigdb.checksum([0x4E800020]), 0x4C000020)
        # addi r3,r3,1 then blr: the first value rotated left by 17, xor the second
        a = 0x38630001 & 0xFC000000 | 0x38630001 & 0x03FF0000
        rot = ((a << 17) | (a >> 15)) & 0xFFFFFFFF
        self.assertEqual(sigdb.checksum([0x38630001, 0x4E800020]), rot ^ 0x4C000020)
        self.assertEqual(sigdb.checksum([]), 0)

    def test_operands_do_not_count(self):
        # branch targets (primary 18) and immediates' low 16 bits are ignored
        self.assertEqual(sigdb.checksum([0x48000010]), sigdb.checksum([0x48001230]))
        self.assertEqual(sigdb.checksum([0x38630001]), sigdb.checksum([0x3863FFFF]))
        self.assertNotEqual(sigdb.checksum([0x38630001]), sigdb.checksum([0x38830001]))
        # paired singles: ps_add and ps_sub differ
        self.assertNotEqual(sigdb.checksum([0x1000002A]), sigdb.checksum([0x10000028]))


    def test_every_form(self):
        # every primary opcode with operand bits set, the paired-single sub-opcodes with and
        # without their bits 21-25 (0/8/16/21/22 vs others), primary 59 below and above 16,
        # primary 63's extended bits; value from Dolphin's rule (the old tool gives the same)
        words = [(p << 26) | 0x02A5A7C9 for p in range(64)]
        words += [(4 << 26) | 0x00A5A7C0 | s for s in (0, 8, 16, 21, 22, 10, 40)]
        words += [(59 << 26) | 0x00A5A7C0 | s for s in (5, 15, 16, 30)]
        words += [(63 << 26) | 0x00A5A000 | x for x in (0x7FF, 0x024, 0x590)]
        self.assertEqual(sigdb.checksum(words), 0x02E58AC4)


class Naming(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        code = [0x9421FFF0, 0x7C0802A6, 0x38630001, 0x4E800020,    # 16 bytes
                0x38600000, 0x4E800020]                            # 8 bytes: too short
        self.dol = os.path.join(self.dir.name, 'main.dol')
        open(self.dol, 'wb').write(make_dol(code))
        self.funcs = os.path.join(self.dir.name, 'functions.json')
        json.dump([{'start': 0x80004000, 'end': 0x80004010}, {'start': 0x80004010, 'end': 0x80004018}],
                  open(self.funcs, 'w'))
        self.sum0 = sigdb.checksum(code[:4])
        self.sum1 = sigdb.checksum(code[4:])

    def run_tool(self, db, dol=None):
        return subprocess.run([sys.executable, os.path.join(TOOLS, 'sigdb.py'), dol or self.dol, self.funcs, db],
                              capture_output=True).returncode

    def write_funcs(self, funcs):
        json.dump(funcs, open(self.funcs, 'w'))

    def test_dsy(self):
        db = os.path.join(self.dir.name, 'db.dsy')
        open(db, 'wb').write(dsy([(self.sum0, 12, 'wrong_size'), (self.sum0, 16, 'first\tlib.a obj.o'),
                                  (self.sum0, 16, 'second'), (self.sum1, 8, 'too_short')]))
        self.assertEqual(self.run_tool(db), 0)
        funcs = json.load(open(self.funcs))
        self.assertEqual(funcs[0]['sig'], 'first\tlib.a obj.o')
        self.assertNotIn('sig', funcs[1])

    def test_names(self):
        db = os.path.join(self.dir.name, 'sdk_names.txt')
        open(db, 'w').write('# comment\n\n80004010 OSReport\n80004000 two  words \n')
        self.assertEqual(self.run_tool(db), 0)
        funcs = json.load(open(self.funcs))
        self.assertEqual([f['sig'] for f in funcs], ['two  words ', 'OSReport'])

    def test_name_kept_to_127_characters(self):
        db = os.path.join(self.dir.name, 'db.dsy')
        open(db, 'wb').write(dsy([(self.sum0, 16, 'N' * 128)]))
        self.assertEqual(self.run_tool(db), 0)
        self.assertEqual(json.load(open(self.funcs))[0]['sig'], 'N' * 127)

    def test_size_in_whole_words(self):
        # end = start + 18: four whole words, matched as a 16-byte function
        self.write_funcs([{'start': 0x80004000, 'end': 0x80004012}])
        db = os.path.join(self.dir.name, 'db.dsy')
        open(db, 'wb').write(dsy([(self.sum0, 18, 'size18'), (self.sum0, 16, 'size16')]))
        self.assertEqual(self.run_tool(db), 0)
        self.assertEqual(json.load(open(self.funcs))[0]['sig'], 'size16')

    def test_outside_main_dol(self):
        # any function outside main.dol stops the .dsy mode, a short one too
        db = os.path.join(self.dir.name, 'db.dsy')
        open(db, 'wb').write(dsy([(self.sum0, 16, 'x')]))
        for end in (0x81700010, 0x81700008):
            self.write_funcs([{'start': 0x80004000, 'end': 0x80004010}, {'start': 0x81700000, 'end': end}])
            self.assertEqual(self.run_tool(db), 1)
        # a missing main.dol is an error in both modes
        names = os.path.join(self.dir.name, 'n.txt')
        open(names, 'w').write('80004000 A\n')
        missing = os.path.join(self.dir.name, 'none.dol')
        self.assertEqual(self.run_tool(names, missing), 1)
        self.assertEqual(self.run_tool(db, missing), 1)

    def test_command_line(self):
        tool = os.path.join(TOOLS, 'sigdb.py')
        r = subprocess.run([sys.executable, tool, '--help'], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0)
        self.assertIn('sigdb.py <main.dol> <functions.json> <database>', r.stdout)
        self.assertEqual(subprocess.run([sys.executable, tool, 'a', 'b'], capture_output=True).returncode, 2)

    def test_real_database(self):
        # an entry of the bundled totaldb.dsy, end to end: four words made to have its checksum
        db = os.path.join(TOOLS, 'data', 'totaldb.dsy')
        if not os.path.exists(db):
            self.skipTest('no tools/data/totaldb.dsy')
        open(self.dol, 'wb').write(make_dol([0x8009F6EB, 0xB5CE185A, 0x7C1AB6DD, 0xD1C60000]))
        self.write_funcs([{'start': 0x80004000, 'end': 0x80004010}])
        self.assertEqual(self.run_tool(db), 0)
        self.assertEqual(json.load(open(self.funcs))[0]['sig'], 'glx_SetLoadCallback(unsigned long (*)(unsigned long))')

    def test_errors_leave_the_file(self):
        before = open(self.funcs).read()
        bad = os.path.join(self.dir.name, 'bad.txt')
        open(bad, 'w').write('80004000\n')
        short = os.path.join(self.dir.name, 'short.dsy')
        open(short, 'wb').write(struct.pack('<I', 3))
        for db in (bad, short, os.path.join(self.dir.name, 'missing.dsy')):
            self.assertEqual(self.run_tool(db), 1)
            self.assertEqual(open(self.funcs).read(), before)


if __name__ == '__main__':
    unittest.main()
