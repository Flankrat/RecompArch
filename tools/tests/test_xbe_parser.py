# SPDX-License-Identifier: GPL-3.0-or-later
"""cores/xbox/toolkit/tools/xbe_parser on an Xbox program made up here (no game data)."""
import importlib.util
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLKIT = os.path.join(os.path.dirname(__file__), '..', '..', 'cores', 'xbox', 'toolkit')
BASE = 0x10000


def load(name):
    """tools.xbe_parser.<name> of the toolkit, without its other steps (the package 'tools' is the toolkit's)."""
    folder = os.path.join(TOOLKIT, 'tools', 'xbe_parser')
    pack = importlib.util.spec_from_file_location('ra_xbe_parser', os.path.join(folder, '__init__.py'),
                                                  submodule_search_locations=[folder])
    module = importlib.util.module_from_spec(pack)
    sys.modules['ra_xbe_parser'] = module
    pack.loader.exec_module(module)
    return importlib.import_module('ra_xbe_parser.' + name)


def made_up_xbe(debug=False):
    d = bytearray(0x1400)

    def u32(at, *values):
        struct.pack_into(f'<{len(values)}I', d, at, *values)
    d[0:4] = b'XBEH'
    u32(0x104, BASE, 0x400, 0x3000, 0x178, 1000000000, BASE + 0x180, 2, BASE + 0x360)
    hide = (0x94859D4B, 0xEFB1F152) if debug else (0xA8FC57AB, 0x5B6D40B6)
    u32(0x128, 0x11010 ^ hide[0], 0x12080)               # entry point, thread-local data
    u32(0x14C, BASE + 0x3E0)
    u32(0x158, 0x12000 ^ hide[1])
    u32(0x160, 1, BASE + 0x3D0)
    u32(0x188, 0x12345678)
    d[0x18C:0x18C + 8] = 'Test'.encode('utf-16-le')
    u32(0x360, 0x16, 0x11000, 0x1000, 0x1000, 0x200, BASE + 0x3F0)          # .text
    u32(0x360 + 56, 0x03, 0x12000, 0x1000, 0x1200, 0x200, BASE + 0x3F6)     # .data
    struct.pack_into('<8s4H', d, 0x3D0, b'XAPILIB', 1, 0, 5849, 0x4001)
    d[0x3E0:0x3E8] = b'D:\\a.exe'
    d[0x3F0:0x3FC] = b'.text\0.data\0'
    u32(0x1200, 0x80000001, 0x80000000 | 184, 0x80000000 | 370, 0)
    u32(0x1280, 0, 0, 0x12100, 0, 20)
    return bytes(d)


class XbeParserTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.path = os.path.join(self.tmp.name, 'default.xbe')

    def parse(self, data):
        with open(self.path, 'wb') as f:
            f.write(data)
        return load('xbe_parser').XBEParser(self.path).parse()

    def test_reads_the_header(self):
        for debug in (False, True):
            x = self.parse(made_up_xbe(debug))
            self.assertEqual((x.header.kind, x.header.entry_point, x.header.kernel_thunk_addr),
                             ('debug' if debug else 'retail', 0x11010, 0x12000))
            self.assertEqual([(s.name, s.virtual_addr, s.raw_addr, s.raw_size) for s in x.sections],
                             [('.text', 0x11000, 0x1000, 0x200), ('.data', 0x12000, 0x1200, 0x200)])
            self.assertEqual([(k.ordinal, k.name, k.thunk_addr) for k in x.kernel_imports],
                             [(1, 'AvGetSavedDataAddress', 0x12000), (184, 'NtAllocateVirtualMemory', 0x12004),
                              (370, 'Unknown_370', 0x12008)])
            self.assertEqual((x.title, x.title_id, x.build_path, x.tls), ('Test', 0x12345678, 'D:\\a.exe', (0x12100, 20)))

    def test_writes_the_summary_the_next_step_reads(self):
        with open(self.path, 'wb') as f:
            f.write(made_up_xbe())
        out = os.path.join(self.tmp.name, 'default_analysis.json')
        subprocess.run([sys.executable, '-B', '-m', 'tools.xbe_parser', self.path, '--json', out], cwd=TOOLKIT, check=True,
                       capture_output=True)
        with open(out) as f:
            j = json.load(f)
        self.assertEqual((j['entry_point'], j['xdk_version'], j['sections'][0]['flags'], j['sections'][0]['executable']),
                         ('0x00011010', 5849, 'PRE, X, HRO', True))
        self.assertEqual(j['tls'], {'index_addr': '0x00012100', 'zero_fill_size': 20})

    def test_refuses_another_file(self):
        with self.assertRaises(ValueError):
            self.parse(b'MZ' + bytes(4000))

    def test_a_cut_off_file_is_a_sentence(self):
        whole = made_up_xbe()
        for size in list(range(4, 0x500, 3)) + [0x1000, 0x11FF, 0x1200, len(whole) - 1]:
            with self.assertRaisesRegex(ValueError, 'cut off or damaged: .* Install the game again', msg=size):
                self.parse(whole[:size])
        # what a player's build log ends with: that sentence, not Python's own report of an error
        with open(self.path, 'wb') as f:
            f.write(whole[:0x300])
        r = subprocess.run([sys.executable, '-B', '-m', 'tools.xbe_parser', self.path], cwd=TOOLKIT, capture_output=True, text=True)
        self.assertEqual(r.returncode, 1)
        self.assertRegex(r.stderr, r"^\S.*default\.xbe can't be read: the file is cut off or damaged: [^\n]*\n$")

    def test_a_damaged_header_is_a_sentence(self):
        whole = made_up_xbe()
        for at in range(0x104, 0x3F0, 4):
            for value in (0, 1, 0x7FFFFFFF, 0xFFFFFFFF):
                d = bytearray(whole)
                struct.pack_into('<I', d, at, value)
                try:
                    self.parse(bytes(d))
                except ValueError as e:
                    self.assertIn('cut off or damaged', str(e))

    def test_the_kernels_names(self):
        names = load('kernel_exports').KERNEL_EXPORTS
        self.assertEqual(len(names), 371)
        self.assertEqual(set(range(1, 379)) - set(names), set(range(367, 374)))


if __name__ == '__main__':
    unittest.main()
