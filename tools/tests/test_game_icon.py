# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/game_icon.py (the program's icon from the game's banner) on made-up data:
texture decoding, U8 archives, TPL files, picking and stacking pictures, the .ico file.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import shutil
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import game_icon as gi   # noqa: E402

RED, CLEAR = 0xFC00, 0x0000   # RGB5A3: opaque red, fully transparent


def rgb5a3_texture(w, h, pixel):
    """RGB5A3 data in 4x4 tiles for pixel(x, y) -> 16-bit value."""
    out = b''
    for by in range(0, h, 4):
        for bx in range(0, w, 4):
            for y in range(by, by + 4):
                for x in range(bx, bx + 4):
                    out += struct.pack('>H', pixel(x, y))
    return out


def tpl(w, h, pixel):
    """A TPL file with one RGB5A3 image."""
    data = rgb5a3_texture(w, h, pixel)
    head = b'\x00\x20\xAF\x30' + struct.pack('>II', 1, 0x0C)
    table = struct.pack('>II', 0x14, 0)
    image = struct.pack('>HHII', h, w, 5, 0x40) + bytes(0x40 - 0x14 - 12)
    return head + table + image + data


def u8(files):
    """A U8 archive of {path: bytes} with one level of folders."""
    nodes, names, blobs = [], b'\0', b''
    tree = {}
    for path, data in files.items():
        folder, _, name = path.rpartition('/')
        tree.setdefault(folder, []).append((name, data))
    entries = [('dir', '', None, None)]
    for folder, items in tree.items():
        if folder:
            entries.append(('dir', folder, len(entries), len(entries) + 1 + len(items)))
        for name, data in items:
            entries.append(('file', name, data, None))
    count = len(entries)
    name_offsets = []
    for kind, name, _, _ in entries:
        name_offsets.append(len(names) - 1 if not name else len(names))
        if name:
            names += name.encode() + b'\0'
    data_start = 0x20 + 12 * count + len(names)
    data_start = (data_start + 31) & ~31
    for (kind, name, a, b), noff in zip(entries, name_offsets):
        if kind == 'dir':
            nodes.append(struct.pack('>III', 0x01000000 | (noff if name else 0), 0, count if not name else b))
        else:
            nodes.append(struct.pack('>III', noff, data_start + len(blobs), len(a)))
            blobs += a
    header = b'\x55\xAA\x38\x2D' + struct.pack('>III', 0x20, 12 * count + len(names), data_start) + bytes(16)
    body = header + b''.join(nodes) + names
    return body + bytes(data_start - len(body)) + blobs


class IconTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.dir)   # this test's own temporary folder

    def install(self, bnr, game_id=b'TESTE1'):
        for rel, data in (('files/opening.bnr', bnr), ('sys/boot.bin', game_id + bytes(0x43A))):
            p = os.path.join(self.dir, *rel.split('/'))
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, 'wb') as fp:
                fp.write(data)
        return self.dir

    def test_rgb5a3_and_tiles(self):
        rows = gi.decode_texture(5, 8, 4, rgb5a3_texture(8, 4, lambda x, y: RED if x == 5 else CLEAR))
        self.assertEqual(rows[2][5], (255, 0, 0, 255))
        self.assertEqual(rows[2][4][3], 0)
        self.assertEqual(gi._rgb5a3(0x7F00)[3], 255)       # ARGB3444 with the top alpha (7)
        self.assertEqual(gi._rgb5a3(0x0F00)[:1], (255,))    # alpha 0, red 15

    def test_gamecube_banner(self):
        bnr = b'BNR1' + bytes(0x1C) + rgb5a3_texture(96, 32, lambda x, y: RED if 10 <= x < 20 else CLEAR)
        w, h, rows = gi.crop(*gi.game_picture(self.install(bnr + bytes(0x1960 - len(bnr)))))
        self.assertEqual((w, h), (10, 32))

    def wii_banner(self, icon_files):
        icon_bin = b'IMD5' + bytes(0x1C) + u8(icon_files)
        return bytes(0x40) + b'IMET' + bytes(0x600 - 0x44) + u8({'meta/icon.bin': icon_bin})

    def test_wii_icon_prefers_the_logo(self):
        bg = tpl(16, 8, lambda x, y: 0x8000 | (x * 2 << 10) | (y * 4 << 5))   # many colours
        logo = tpl(8, 4, lambda x, y: RED)
        path = self.install(self.wii_banner({'arc/timg/bg.tpl': bg, 'arc/timg/my_logo.tpl': logo,
                                             'arc/timg/my_logo_sdw.tpl': logo}))
        w, h, rows = gi.game_picture(path)
        self.assertEqual((w, h), (8, 4))

    def test_recipe_parts_and_bands(self):
        # two pictures above each other with a transparent row between: band 0 and band 1
        atlas = tpl(8, 8, lambda x, y: RED if y < 3 or (y >= 4 and x < 4) else CLEAR)
        path = self.install(self.wii_banner({'arc/timg/atlas.tpl': atlas}))
        w, h, rows = gi.recipe_picture(path, [{'texture': 'atlas.tpl', 'band': 1},
                                              {'texture': 'atlas.tpl', 'band': 0, 'regions': 'J'}])
        self.assertEqual((w, h), (4, 4))                  # band 0 is for Japan only
        w, h, _ = gi.recipe_picture(path, [{'texture': 'atlas.tpl', 'band': 0}, {'texture': 'atlas.tpl', 'band': 1}])
        self.assertEqual((w, h), (8, 3 + 2 + 4))          # stacked with a 2-pixel gap
        with self.assertRaises(gi.IconError):
            gi.recipe_picture(path, [{'texture': 'atlas.tpl', 'band': 5}])

    def test_recipe_crop_of_the_banner(self):
        # a GameCube banner: opaque black on the left, red from x = 40
        bnr = b'BNR1' + bytes(0x1C) + rgb5a3_texture(96, 32, lambda x, y: RED if x >= 40 else 0x8000)
        path = self.install(bnr)
        w, h, rows = gi.recipe_picture(path, [{'crop': [36, 0, 8, 32]}])
        self.assertEqual((w, h), (8, 32))
        self.assertEqual((rows[0][3], rows[0][4]), ((0, 0, 0, 255), (255, 0, 0, 255)))
        with self.assertRaises(gi.IconError):
            gi.recipe_picture(path, [{'crop': [90, 0, 32, 32]}])   # past the right edge

    def test_icon_file(self):
        bnr = b'BNR1' + bytes(0x1C) + rgb5a3_texture(96, 32, lambda x, y: RED)
        out = os.path.join(self.dir, 'out')
        gi.write_icon(self.install(bnr), out)
        with open(os.path.join(out, 'icon.ico'), 'rb') as fp:
            data = fp.read()
        _, kind, count = struct.unpack_from('<HHH', data)
        self.assertEqual((kind, count), (1, len(gi.SIZES)))
        size, _, _, _, _, bpp, length, offset = struct.unpack_from('<BBBBHHII', data, 6)
        self.assertEqual((size, bpp), (0, 32))            # 256 is written as 0
        self.assertEqual(data[offset:offset + 8], b'\x89PNG\r\n\x1a\n')
        # 3:1 picture centred in the square: transparent above and below
        rows = gi.square(96, 32, gi.decode_texture(5, 96, 32, rgb5a3_texture(96, 32, lambda x, y: RED)), 48)
        self.assertEqual(rows[0][24][3], 0)
        self.assertEqual(rows[24][24], (255, 0, 0, 255))


class XboxPictureTest(unittest.TestCase):
    def test_png_round_trip(self):
        rows = [[(x * 40, y * 60, 7, 200 + x) for x in range(5)] for y in range(3)]
        self.assertEqual(gi.png_rows(gi.png(rows)), (5, 3, rows))

    def test_xdbf_title_picture(self):
        pic, other = b'TITLE-PNG', b'ACHIEVEMENT'
        entries = struct.pack('>HQII', 2, 0x1234, 0, len(other)) + struct.pack('>HQII', 2, 0x8000, len(other), len(pic))
        head = b'XDBF' + struct.pack('>IIIII', 0x10000, 2, 2, 0, 0)
        self.assertEqual(gi.xdbf_image(head + entries + other + pic), pic)

    def test_xbe_dxt1_title_picture(self):
        # a 4x4 DXT1 texture of one block: colour 0 red, all pixels index 0
        block = struct.pack('<HHI', 0xF800, 0x0000, 0)
        fmt = (0x0C << 8) | (2 << 20) | (2 << 24)   # DXT1, 4 x 4
        xpr = b'XPR0' + struct.pack('<II', 0x40 + len(block), 0x40) + struct.pack('<5I', 0, 0, 0, fmt, 0)
        xpr += bytes(0x40 - len(xpr)) + block
        base, sec_hdr, name_at, raw_at = 0x10000, 0x200, 0x300, 0x400
        d = bytearray(raw_at) + xpr
        d[0:4] = b'XBEH'
        struct.pack_into('<I', d, 0x104, base)
        struct.pack_into('<II', d, 0x11C, 1, base + sec_hdr)
        struct.pack_into('<6I', d, sec_hdr, 0, 0, 0, raw_at, len(xpr), base + name_at)
        d[name_at:name_at + 10] = b'$$XTIMAGE\0'
        path = os.path.join(tempfile.mkdtemp(), 'default.xbe')
        with open(path, 'wb') as fp:
            fp.write(d)
        try:
            w, h, rows = gi.xbe_picture(path)
        finally:
            shutil.rmtree(os.path.dirname(path))   # this test's own temporary folder
        self.assertEqual((w, h), (4, 4))
        self.assertEqual(rows[3][3], (255, 0, 0, 255))

    def test_lzx_compressed_xex(self):
        from test_lzx import stored   # an LZX stream of uncompressed blocks
        base, res_at, pic = 0x82000000, 0x9000, b'XDBF-RESOURCE'
        image = bytearray(0xA000)
        image[res_at:res_at + len(pic)] = pic
        stream = stored([bytes(image)])

        def block(chunks, next_size):
            """A block of the stored data: the next block's size, a SHA-1, sized chunks, 0."""
            return (struct.pack('>I', next_size) + bytes(20)
                    + b''.join(struct.pack('>H', len(c)) + c for c in chunks) + b'\0\0')
        half = len(stream) // 2
        b2 = block([stream[half:]], 0)
        b1 = block([stream[:1000], stream[1000:half]], len(b2))
        res_ptr, fmt_ptr, sec_off, data_off = 0x80, 0xC0, 0x100, 0x400
        d = bytearray(data_off)
        struct.pack_into('>4sIIIII', d, 0, b'XEX2', 0, data_off, 0, sec_off, 2)
        struct.pack_into('>IIII', d, 0x18, 0x2FF, res_ptr, 0x3FF, fmt_ptr)   # optional headers
        struct.pack_into('>I8sII', d, res_ptr, 20, b'TEST', base + res_at, len(pic))
        # file format: not encrypted, LZX ("normal"), 64 KB window, first block's size
        struct.pack_into('>IHHII', d, fmt_ptr, 36, 0, 2, 0x10000, len(b1))
        struct.pack_into('>I', d, sec_off + 4, len(image))      # image size
        struct.pack_into('>I', d, sec_off + 0x110, base)        # load address
        path = os.path.join(tempfile.mkdtemp(), 'default.xex')
        with open(path, 'wb') as fp:
            fp.write(d + b1 + b2)
        try:
            self.assertEqual(gi.xex_resource(path, 'TEST'), pic)
        finally:
            shutil.rmtree(os.path.dirname(path))   # this test's own temporary folder

    def package(self, own=b'', title=b'', magic=b'PIRS'):
        """An Xbox 360 content package's header with the two pictures (nothing after it)."""
        d = bytearray(0xA000)
        d[0:4] = magic
        struct.pack_into('>II', d, 0x1712, len(own), len(title))
        d[0x171A:0x171A + len(own)] = own
        d[0x571A:0x571A + len(title)] = title
        return bytes(d)

    def folder(self, **files):
        path = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, path)   # this test's own temporary folder
        for name, data in files.items():
            with open(os.path.join(path, name.replace('_', '.')), 'wb') as fp:
                fp.write(data)
        return path

    def xex(self, encrypted, pic):
        """A made-up, uncompressed default.xex whose title resource is an XDBF with pic."""
        xdbf = (b'XDBF' + struct.pack('>IIIII', 0x10000, 1, 1, 0, 0) + struct.pack('>HQII', 2, 0x8000, 0, len(pic)) + pic)
        res_ptr, exec_ptr, fmt_ptr, sec_off, data_off, base = 0x80, 0xA0, 0xC0, 0x100, 0x400, 0x82000000
        d = bytearray(data_off)
        struct.pack_into('>4sIIIII', d, 0, b'XEX2', 0, data_off, 0, sec_off, 3)
        struct.pack_into('>IIIIII', d, 0x18, 0x2FF, res_ptr, 0x3FF, fmt_ptr, 0x40006, exec_ptr)
        struct.pack_into('>I8sII', d, res_ptr, 20, b'11223344', base + 0x20, len(xdbf))
        struct.pack_into('>I', d, exec_ptr + 12, 0x11223344)
        struct.pack_into('>IHH', d, fmt_ptr, 8, int(encrypted), 0)
        struct.pack_into('>I', d, sec_off + 0x110, base)
        return bytes(d) + bytes(0x20) + xdbf

    def test_xbox360_picture_from_nxeart(self):
        red, blue = (gi.png([[c] * 4 for _ in range(4)]) for c in ((255, 0, 0, 255), (0, 0, 255, 255)))
        # the title's picture before the package's own; nothing of default.xex is read
        path = self.folder(default_xex=b'XEX2', nxeart=self.package(own=blue, title=red))
        w, h, rows = gi.game_picture(path)
        self.assertEqual((w, h, rows[0][0]), (4, 4, (255, 0, 0, 255)))
        path = self.folder(default_xex=b'XEX2', NXEART=self.package(own=blue, magic=b'LIVE'))
        self.assertEqual(gi.game_picture(path)[2][0][0], (0, 0, 255, 255))

    def test_xbox360_picture_from_a_plain_executable(self):
        green = gi.png([[(0, 255, 0, 255)] * 4 for _ in range(4)])
        for files in ({}, {'nxeart': self.package()}, {'nxeart': b'PIRS'}, {'nxeart': b'?' * 0xA000}):
            path = self.folder(default_xex=self.xex(False, green), **files)
            self.assertEqual(gi.game_picture(path)[2][3][3], (0, 255, 0, 255))

    def test_encrypted_executable_is_not_read(self):
        path = self.folder(default_xex=self.xex(True, gi.png([[(0, 255, 0, 255)] * 4 for _ in range(4)])))
        with self.assertRaisesRegex(gi.IconError, 'encrypted'):
            gi.game_picture(path)
        out = os.path.join(path, 'out')
        self.assertEqual(gi.main([path, out]), 1)
        self.assertFalse(os.path.exists(out))          # an earlier picture stays as it is
        self.assertEqual(gi.main([path, out, '--or-placeholder']), 0)
        with open(os.path.join(out, 'icon.png'), 'rb') as fp:
            w, h, rows = gi.png_rows(fp.read())
        self.assertEqual((w, h), (256, 256))
        self.assertEqual((rows[0][0][3], rows[128][128][3], rows[128][40][3]), (0, 0, 255))   # a disc with a hole


if __name__ == '__main__':
    unittest.main()
