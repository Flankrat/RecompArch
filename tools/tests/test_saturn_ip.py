# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/saturn_ip.py on headers made here (no disc's data).

  python -m unittest discover -s tools/tests -v
"""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import saturn_ip as S  # noqa: E402


def header(device=b'CD-1/1  ', areas=b'JU', peripherals=b'JTW', stacks=(0, 0), first=0x06004000, size=0,
           hardware=b'SEGA SEGASATURN '):
    text = (hardware + b'RECOMPARCH TEST '.ljust(16) + b'TEST-0001 ' + b'V1.000' + b'20261222' + device +
            areas.ljust(16) + peripherals.ljust(16) + b'A   TEST DISC'.ljust(0x70) + bytes(16))
    return (text + struct.pack('>6I', 0x1000, 0, *stacks, first, size)).ljust(S.SECTOR * 16, b'\0')


def plan(head, files=(('ZZZ.BIN', 200, 5000, False), ('A.BIN', 300, 10, False))):
    return S.boot_plan(lambda sector, count: head[sector * S.SECTOR:(sector + count) * S.SECTOR], lambda: list(files))


class HeaderTest(unittest.TestCase):
    def test_fields(self):
        h = S.parse_header(header(device=b'CD-2/3  ', stacks=(0x060FF000, 0x060FE000)))
        self.assertEqual((h.product, h.version, h.date, h.title), ('TEST-0001', 'V1.000', '20261222', 'A TEST DISC'))
        self.assertEqual((h.disc, h.discs, h.areas, h.peripherals), (2, 3, 'JU', 'JTW'))
        self.assertEqual((h.master_stack, h.slave_stack), (0x060FF000, 0x060FE000))
        self.assertIn('multitap, RAM cartridge', S.describe(h))

    def test_defaults(self):
        h = S.parse_header(header(device=b'        ', areas=b'J?', peripherals=b''))
        self.assertEqual((h.disc, h.discs, h.areas, h.peripherals), (1, 1, 'J', ''))
        self.assertEqual((h.master_stack, h.slave_stack), (0x06002000, 0x06001000))
        h = S.parse_header(header(device=b'CD-1/\xB9  '))        # (a raised 1: looks like a digit, is no number)
        self.assertEqual((h.disc, h.discs), (1, 1))

    def test_not_a_saturn_disc(self):
        for data in (b'', header()[:0x80], header(hardware=b'SEGA DREAMCAST  ')):
            with self.assertRaises(S.SaturnDiscError):
                S.parse_header(data)


class BootPlanTest(unittest.TestCase):
    def test_first_file_on_the_disc_not_by_name(self):
        p = plan(header(), (('DIR', 180, 2048, True), ('ZZZ.BIN', 200, 5000, False), ('A.BIN', 300, 10, False)))
        self.assertEqual((p.name, p.sector, p.size, p.address, p.notes), ('ZZZ.BIN', 200, 5000, 0x06004000, []))

    def test_uncached_address_is_the_same_place(self):
        self.assertEqual(plan(header(first=0x26004000)).address, 0x06004000)
        self.assertEqual(plan(header(first=0x00200000)).address, 0x00200000)

    def test_size_in_the_header(self):
        self.assertEqual(plan(header(size=5000)).notes, [])
        p = plan(header(size=4096))
        self.assertEqual((p.size, len(p.notes)), (5000, 1))

    def test_refused(self):
        for head, files in ((header(first=0), None), (header(first=0x060FF000), None),       # past the end of RAM
                            (header(first=0x05E00000), None), (header(first=0xC6004000), None),
                            (header(), ()), (header(), (('D', 1, 2048, True),)), (header(), (('E', 1, 0, False),))):
            with self.assertRaises(S.SaturnDiscError):
                plan(head) if files is None else plan(head, files)


if __name__ == '__main__':
    unittest.main()
