# SPDX-License-Identifier: GPL-3.0-or-later
"""The disc readers (tools/disc) and the PlayStation's boot files (tools/ps1) on small discs made
here: every sector size, sheets with one and many files, and images that are cut off or damaged
(those must end in one clear message, never in a crash or an endless loop).

  python -m unittest discover -s tools/tests -p test_disc_images.py
"""
import os
import random
import struct
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from disc import image, iso9660                  # noqa: E402
from ps1 import boot, exe                        # noqa: E402


def both(v, size):
    return v.to_bytes(size, 'little') + v.to_bytes(size, 'big')


def record(name, lba, size, is_dir=False, xa=0):
    n = name if isinstance(name, bytes) else name.encode()
    r = b'\0' + both(lba, 4) + both(size, 4) + bytes(7) + bytes([2 if is_dir else 0, 0, 0]) + both(1, 2) + bytes([len(n)]) + n
    r += b'\0' * (len(r) % 2 == 0)
    if xa:
        r += bytes(4) + xa.to_bytes(2, 'big') + b'XA' + bytes(6)
    return bytes([len(r) + 1]) + r


def volume(files, start=0, room=1):
    """User sectors of a disc: `files` {path: bytes} (one directory deep), its volume at `start`.
    room: how many sectors each directory in the root has."""
    folders = sorted({p.split('/')[0] for p in files if '/' in p})
    root, at = start + 18, start + 19
    where = {}
    for d in folders:
        where[d] = at
        at += room
    body = {}
    for p, data in files.items():
        where[p] = at
        for n in range(0, max(len(data), 1), 2048):
            body[at] = data[n:n + 2048].ljust(2048, b'\0')
            at += 1

    def directory(own, names):
        out = record(b'\0', own, 2048, True) + record(b'\1', root, 2048, True)
        for name, path in names:
            out = out.ljust(2048 * (len(out) // 2048 + 1), b'\0') if len(out) % 2048 > 1900 else out   # (records stay whole)
            out += record(name, where[path], 2048 * room if path in folders else len(files[path]), path in folders,
                          xa=0x0D55 if path not in folders else 0x8D55)
        return out.ljust(2048, b'\0')

    def whole(sectors, at, data):
        for n in range(0, len(data), 2048):
            sectors[at + n // 2048] = data[n:n + 2048].ljust(2048, b'\0')
    body[root] = directory(root, [(d, d) for d in folders] + [(p + ';1', p) for p in files if '/' not in p])
    for d in folders:
        whole(body, where[d], directory(where[d], [(p.split('/')[1] + ';1', p) for p in files if p.startswith(d + '/')]))
    pvd = bytearray(2048)
    pvd[:7] = b'\1CD001\1'
    pvd[40:72] = b'TEST'.ljust(32)
    pvd[156:190] = record(b'\0', root, 2048, True)[:34]
    body[start + 16] = bytes(pvd)
    body[start + 17] = b'\xffCD001\1'.ljust(2048, b'\0')
    return [body.get(n, bytes(2048)) for n in range(at)]


def raw(sectors, mode=2, first=0):
    out = b''
    for n, d in enumerate(sectors, first + 150):
        m, s, f = n // 4500, n // 75 % 60, n % 75
        head = image.SYNC + bytes([m // 10 << 4 | m % 10, s // 10 << 4 | s % 10, f // 10 << 4 | f % 10, mode])
        out += (head + (bytes(8) if mode == 2 else b'') + d).ljust(2352, b'\0')
    return out


PROGRAM = exe.build(0x80010000, 0x80010008, struct.pack('<4I', 0, 0, 0x03E00008, 0))
CNF = b'BOOT = cdrom:\\GAME\\TEST_000.01;1\r\nTCB = 4\r\nEVENT = 10\r\nSTACK = 801FFFF0\r\n'
FILES = {'SYSTEM.CNF': CNF, 'GAME/TEST_000.01': PROGRAM, 'GAME/BIG.DAT': bytes(range(256)) * 20, 'EMPTY.TXT': b''}


class Discs(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.folder = t.name

    def file(self, name, data):
        path = os.path.join(self.folder, name)
        with open(path, 'wb') as f:
            f.write(data if isinstance(data, bytes) else data.encode())
        return path

    def check(self, path, tracks=1):
        with image.open_image(path) as d:
            self.assertEqual(len(d.tracks), tracks)
            fs = iso9660.FileSystem(d)
            self.assertEqual(fs.volume, 'TEST')
            self.assertEqual([f.name for f in fs.root()], ['GAME', 'SYSTEM.CNF', 'EMPTY.TXT'])   # disc order
            self.assertEqual(sorted(f.path for f in fs.walk()), sorted([*FILES, 'GAME']))
            for p, data in FILES.items():
                self.assertEqual(fs.read(fs.find(p)), data)
            self.assertEqual(fs.find('system.cnf;1').xa, 0x0D55)
            self.assertIsNone(fs.find('GAME/NOTHERE'))
            self.assertIsNone(fs.find('SYSTEM.CNF/X'))
            b = boot.read_boot(fs)
            self.assertEqual((b.program, b.game_id, b.settings['TCB']), ('GAME/TEST_000.01', 'TEST-00001', '4'))
            p = exe.PsxExe.read(fs.read(fs.find(b.program)))
            self.assertEqual((p.base, p.entry, len(p.data), p.stack), (0x80010000, 0x80010008, 2048, 0x801FFFF0))

    def test_every_kind_of_sector(self):
        user = volume(FILES)
        self.check(self.file('a.iso', b''.join(user)))
        self.check(self.file('b.bin', raw(user)))
        self.check(self.file('c.bin', raw(user, 1)))
        self.file('d.bin', b''.join((bytes(8) + d).ljust(2336, b'\0') for d in user))
        self.check(self.file('d.cue', 'FILE "d.bin" BINARY\n  TRACK 01 MODE2/2336\n    INDEX 01 00:00:00\n'))
        with image.open_image(os.path.join(self.folder, 'a.iso')) as d:
            self.assertIsNone(d.read_raw(16))
        with image.open_image(os.path.join(self.folder, 'b.bin')) as d:
            self.assertEqual(len(d.read_raw(16)), 2352)
            self.assertIsNone(d.subq(16))

    def test_one_file_with_sound_tracks(self):
        user = volume(FILES)
        n, sound = len(user), b'\1\2\3\4' * (588 * 200)
        self.file('Game.BIN', raw(user) + sound)

        def t(s):
            return f'{s // 4500:02}:{s // 75 % 60:02}:{s % 75:02}'
        cue = self.file('game.cue', '\ufeffREM made here\r\nFILE "C:\\elsewhere\\game.bin" BINARY\r\n  TRACK 01 MODE2/2352\r\n'
                        f'    INDEX 01 00:00:00\r\n  TRACK 02 AUDIO\r\n    INDEX 00 {t(n)}\r\n    INDEX 01 {t(n + 150)}\r\n'
                        f'  TRACK 03 AUDIO\r\n    PREGAP 00:02:00\r\n    INDEX 01 {t(n + 180)}\r\n')
        self.check(cue, 3)
        with image.open_image(cue) as d:
            got = [(x.number, x.kind, x.start, x.pregap, x.sectors) for x in d.tracks]
            self.assertEqual(got, [(1, 'mode2', 0, 0, n), (2, 'audio', n + 150, 150, 30), (3, 'audio', n + 330, 150, 20)])
            self.assertEqual(d.sectors, n + 350)
            self.assertEqual(d.read_raw(n + 330), sound[:2352])
            self.assertEqual(d.read_raw(n + 200), bytes(2352))      # the gap the sheet only describes
            with self.assertRaises(image.DiscError):
                d.read_data(n + 330)

    def test_one_file_per_track(self):
        user = volume(FILES)
        self.file('g (Track 1).bin', raw(user))
        self.file('g (Track 2).bin', b'\5' * 2352 * 170)
        cue = self.file('g.cue', 'FILE "g (Track 1).bin" BINARY\n TRACK 01 MODE2/2352\n  INDEX 01 00:00:00\n'
                        'FILE "g (Track 2).bin" BINARY\n TRACK 02 AUDIO\n  INDEX 00 00:00:00\n  INDEX 01 00:02:00\n')
        self.check(cue, 2)
        with image.open_image(cue) as d:
            t = d.tracks[1]
            self.assertEqual((t.start, t.pregap, t.sectors), (len(user) + 150, 150, 20))

    def test_sessions_have_lead_out_and_lead_in_between(self):
        user = volume(FILES)
        n = len(user)
        self.file('s1.bin', raw(user))
        self.file('s2.bin', raw([bytes([2]) * 2048] * 160, first=n + 11250))
        self.file('s3.bin', raw([bytes([3]) * 2048] * 160, first=n + 11250 + 160 + 6750))
        cue = self.file('s.cue', 'REM SESSION 01\nFILE "s1.bin" BINARY\n TRACK 01 MODE2/2352\n  INDEX 01 00:00:00\n'
                        'REM SESSION 02\nFILE "s2.bin" BINARY\n TRACK 02 MODE2/2352\n  INDEX 00 00:00:00\n  INDEX 01 00:02:00\n'
                        'REM SESSION 03\nFILE "s3.bin" BINARY\n TRACK 03 MODE2/2352\n  INDEX 00 00:00:00\n  INDEX 01 00:02:00\n')
        self.check(cue, 3)
        with image.open_image(cue) as d:
            got = [(x.number, x.start, x.pregap, x.sectors, x.session) for x in d.tracks]
            # 90 s of lead-out behind the first session, 30 s behind the second, 60 s of lead-in before each later one
            second = n + 6750 + 4500 + 150
            self.assertEqual(got, [(1, 0, 0, n, 1), (2, second, 150, 10, 2), (3, second + 10 + 2250 + 4500 + 150, 150, 10, 3)])
            self.assertEqual(d.read_raw(second), raw([bytes([2]) * 2048], first=second))
            self.assertEqual(d.read_data(second + 10 + 6750 + 150)[:4], b'\3' * 4)

    def test_tracks_with_different_sector_sizes_in_one_file(self):
        user = volume(FILES)
        n, sound = len(user), bytes(range(147)) * 16 * 20
        self.file('mixed.bin', b''.join((bytes(8) + d).ljust(2336, b'\0') for d in user) + sound)
        cue = self.file('mixed.cue', 'FILE "mixed.bin" BINARY\n TRACK 01 MODE2/2336\n  INDEX 01 00:00:00\n'
                        f' TRACK 02 AUDIO\n  INDEX 01 00:{n // 75:02}:{n % 75:02}\n')
        self.check(cue, 2)
        with image.open_image(cue) as d:
            self.assertEqual((d.tracks[1].start, d.tracks[1].sectors), (n, 20))
            self.assertEqual(d.read_raw(n + 3), sound[3 * 2352:4 * 2352])

    def test_the_sector_knows_its_mode_better_than_the_sheet(self):
        self.file('m.bin', raw(volume(FILES), 2))
        self.check(self.file('m.cue', 'FILE "m.bin" BINARY\n TRACK 01 MODE1/2352\n  INDEX 01 00:00:00\n'))

    def test_a_directory_longer_than_a_sector(self):
        files = {f'MANY/FILE{n:03}.DAT': bytes([n]) for n in range(100)}
        with image.open_image(self.file('many.iso', b''.join(volume(files, room=4)))) as d:
            fs = iso9660.FileSystem(d)
            self.assertEqual([f.path for f in fs.list(fs.find('MANY'))], list(files))
            self.assertEqual(fs.read(fs.find('MANY/FILE099.DAT')), b'\x63')

    def test_a_volume_later_on_the_disc(self):
        path = self.file('two.iso', b''.join(volume(FILES) + [bytes(2048)] * 200)[:2048 * 150]
                         + b''.join(volume({'SECOND.TXT': b'hello'}, 150)[150:]))
        with image.open_image(path) as d:
            fs = iso9660.FileSystem(d, start=150)
            self.assertEqual(fs.read(fs.find('SECOND.TXT')), b'hello')

    def test_cso(self):
        user = b''.join(volume(FILES))
        for shift in (0, 3):
            blocks = [user[n:n + 2048] for n in range(0, len(user), 2048)]
            index, body, at = [], b'', 24 + 4 * (len(blocks) + 1)
            at += -at % (1 << shift)
            first = at
            for k, b in enumerate(blocks):
                z = zlib.compressobj(9, zlib.DEFLATED, -15)
                packed = z.compress(b) + z.flush()
                plain = k % 5 == 0
                packed = b if plain else packed
                packed += b'\0' * (-len(packed) % (1 << shift))
                index.append(at >> shift | plain << 31)
                body, at = body + packed, at + len(packed)
            index.append(at >> shift)
            head = b'CISO' + struct.pack('<IQIBBH', 24, len(user), 2048, 1, shift, 0) + struct.pack(f'<{len(index)}I', *index)
            path = self.file('a.cso', head.ljust(first, b'\0') + body)
            self.check(path)
            for bad in (head + body[:len(body) // 2], head[:200], head.ljust(first, b'\0') + bytes(len(body))):
                with self.assertRaises(image.DiscError):
                    with image.open_image(self.file('bad.cso', bad)) as d:
                        for n in range(d.sectors):
                            d.read_data(n)

    def test_gdi(self):
        second = volume(FILES, 45000)[45000:]
        self.file('track01.bin', raw(volume({'A.TXT': b'a'}), 1))
        self.file('track 02.raw', b'\7' * 2352 * 30)
        self.file('track03.bin', raw(second, 1, 45000))
        gdi = self.file('d.gdi', '3\n1 0 4 2352 track01.bin 0\n2 600 0 2352 "track 02.raw" 0\n3 45000 4 2352 track03.bin 0\n')
        with image.open_image(gdi) as d:
            self.assertEqual([(t.kind, t.start, t.session) for t in d.tracks], [('mode1', 0, 1), ('audio', 600, 1), ('mode1', 45000, 2)])
            fs = iso9660.FileSystem(d, start=45000)
            self.assertEqual(fs.read(fs.find('GAME/BIG.DAT')), FILES['GAME/BIG.DAT'])
            with self.assertRaises(image.DiscError):
                d.read_data(30000)
        for text in ('', '2\n1 0 4 2352 track01.bin 0\n', '1\n1 0 9 2352 track01.bin 0\n', '1\n1 0 4 2352 gone.bin 0\n'):
            with self.assertRaises(image.DiscError):
                image.open_image(self.file('bad.gdi', text))

    def test_subheaders_and_several_sectors(self):
        user = volume(FILES)
        d = bytearray(raw(user))
        d[2352 * 5 + 16:2352 * 5 + 24] = b'\1\2\x64\1' * 2
        with image.open_image(self.file('m.bin', bytes(d))) as disc:
            self.assertEqual(disc.subheader(5), b'\1\2\x64\1' * 2)
            self.assertEqual(disc.read_data(16, 3), b''.join(user[16:19]))
        with image.open_image(self.file('m1.bin', raw(user, 1))) as disc:
            self.assertIsNone(disc.subheader(5))

    def test_sheets_that_are_wrong(self):
        self.file('x.bin', bytes(2352 * 10))
        track = ' TRACK 01 MODE2/2352\n  INDEX 01 00:00:00\n'
        for text, says in (('', 'no tracks'), (track, 'before its first FILE'),
                           ('FILE "gone.bin" BINARY\n' + track, "gone.bin, which isn't next to it"),
                           ('FILE "x.bin" MP3\n' + track, 'MP3'),
                           ('FILE "x.bin" BINARY\n TRACK 01 MODE9/1\n', 'MODE9/1'),
                           ('FILE "x.bin" BINARY\n TRACK 01 AUDIO\n', 'no INDEX 01'),
                           ('FILE "x.bin" BINARY\n TRACK 01 AUDIO\n INDEX 01 00:61:00\n', 'not mm:ss:ff'),
                           ('FILE "x.bin" BINARY\n TRACK 01 AUDIO\n INDEX 01 00:09:00\n', 'shorter than'),
                           ('FILE "x.bin" BINARY\n' + track + ' TRACK 02 AUDIO\n  INDEX 01 01:00:00\n', 'shorter than'),
                           ('FILE "x.bin" BINARY\n' + track + ' TRACK 04 AUDIO\n  INDEX 01 00:00:05\n', 'not in order'),
                           # digits that aren't numbers to int()
                           ('FILE "x.bin" BINARY\n TRACK 01 AUDIO\n INDEX 0\u00b2 00:00:00\n', 'no INDEX 01'),
                           ('FILE "x.bin" BINARY\n TRACK 0\u00b9 AUDIO\n INDEX 01 00:00:00\n', 'kind of track'),
                           ('FILE "x.bin" BINARY\n TRACK ' + '1' * 5000 + ' AUDIO\n INDEX 01 00:00:00\n', 'kind of track')):
            with self.subTest(says=says):
                with self.assertRaises(image.DiscError) as e:
                    image.open_image(self.file('x.cue', text))
                self.assertIn(says, str(e.exception))
        for name, data in (('y.bin', b'hello'), ('z.iso', b''), ('c.cso', b'CISO'), ('d.cso', b'CISO' + bytes(17)), ('a.gdi', '\u00b2\n'.encode()),
                           ('b.gdi', b'1\n1 0 4 2048 x.bin ' + b'1' * 5000)):
            with self.assertRaises(image.DiscError):
                image.open_image(self.file(name, data))
        with self.assertRaises(image.DiscError):
            image.open_image(os.path.join(self.folder, 'nothing.iso'))

    def test_damaged_discs_end_in_a_message(self):
        good = b''.join(volume(FILES))
        r = random.Random(5)
        ok = (image.DiscError, iso9660.FileSystemError, boot.BootError, exe.ExeError)
        ended = 0
        for _ in range(800):
            data = bytearray(good)
            for _ in range(r.randrange(1, 12)):
                data[r.randrange(16 * 2048, 20 * 2048 + 400)] = r.randrange(256)
            path = self.file('bad.iso', bytes(data[:r.choice((len(data), r.randrange(1, len(data) // 2048) * 2048))]))
            try:
                with image.open_image(path) as d:
                    fs = iso9660.FileSystem(d)
                    for n, f in enumerate(fs.walk()):
                        self.assertLess(n, 100000)
                        if not f.is_dir and f.size < 1 << 20:
                            fs.read(f)
                    exe.PsxExe.read(fs.read(fs.find(boot.read_boot(fs).program)))
            except ok:
                ended += 1
        self.assertGreater(ended, 250)


class PlayStationFiles(unittest.TestCase):
    def test_programs_that_are_wrong(self):
        for data, says in ((b'MZ', 'not a PlayStation program'), (PROGRAM[:100], 'inside its header'),
                           (PROGRAM[:-1], 'cut off'),
                           (exe.build(0x801FF000, 0x801FF000, bytes(8192)), 'impossible header'),
                           (exe.build(0x80010000, 0x80020000, bytes(8)), 'outside its own bytes')):
            with self.subTest(says=says), self.assertRaises(exe.ExeError) as e:
                exe.PsxExe.read(data)
            self.assertIn(says, str(e.exception))

    def test_names(self):
        self.assertEqual(boot.disc_path('cdrom:\\ZZZZ_123.45;1'), 'ZZZZ_123.45')
        self.assertEqual(boot.disc_path('CDROM:ZZZZ_123.45;1 args'), 'ZZZZ_123.45')
        self.assertEqual(boot.disc_path('cdrom0:\\A\\B.EXE'), 'A/B.EXE')
        self.assertEqual([boot.game_id(x) for x in ('ZZZZ_123.45', 'A/ZZZY_00001', 'MAIN.EXE')],
                         ['ZZZZ-12345', 'ZZZY-00001', ''])
        self.assertEqual(boot.parse_system_cnf(b'boot=cdrom:X\nSTACK = 1\n\0\0junk = 2'), {'BOOT': 'cdrom:X', 'STACK': '1'})


if __name__ == '__main__':
    unittest.main()
