# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/rel_modules.py from an install to out/<id>/relmods/: which files are taken for code modules,
the names they get, what a damaged file does (its module is left to the interpreter, the build goes
on) and when a module is made again. Made-up installs and modules only.

  python tools/tests/test_module_build.py
"""
import contextlib
import io
import json
import os
import random
import struct
import sys
import tempfile
import unittest
import unittest.mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
os.environ.setdefault('RECOMP_GAME', 'melee')   # game_config needs a game to import
import analyze                                                   # noqa: E402
import cvm                                                       # noqa: E402
import game_config                                               # noqa: E402
import modules                                                   # noqa: E402
import patch_sites                                               # noqa: E402
import regions                                                   # noqa: E402
import rel_link                                                  # noqa: E402
import rel_modules                                               # noqa: E402
from test_rel_link import make_rel                               # noqa: E402
from test_rel_modules import make_cvm, make_u8                   # noqa: E402

BLR = 0x4E800020


def module(number, words=16):
    """A module with code of its own: li r3,number again and again (make_rel's relocations fill in the
    first eight words), then blr."""
    raw = bytearray(make_rel())
    code = struct.pack('>I', 0x38600000 | number) * (words - 1) + struct.pack('>I', BLR)
    struct.pack_into('>II', raw, 0x40 + 8, len(raw) | 1, len(code))     # section 1
    return bytes(raw) + code


def section(raw, index, offset=None, size=None):
    """raw with another offset or size in its section table."""
    raw = bytearray(raw)
    if offset is not None:
        struct.pack_into('>I', raw, 0x40 + 8 * index, offset)
    if size is not None:
        struct.pack_into('>I', raw, 0x44 + 8 * index, size)
    return bytes(raw)


def yaz0(raw, says=None):
    padded = raw + bytes(-len(raw) % 8)
    return (b'Yaz0' + struct.pack('>I', len(raw) if says is None else says) + bytes(8)
            + b''.join(b'\xff' + padded[i:i + 8] for i in range(0, len(padded), 8)))


def lz10(raw):
    return b'\x10' + len(raw).to_bytes(3, 'little') + b''.join(b'\0' + raw[i:i + 8] for i in range(0, len(raw), 8))


def crowded(sections=2, imports=1):
    """A module file of 32 KB whose sections are each the whole file, or whose imports all name one list
    of relocations that is half the file."""
    raw = bytearray(32 << 10)
    table, start = 0x4C, 0x400
    middle = start + (len(raw) - start) // 2 & ~7 if imports > 1 else start + 8
    struct.pack_into('>12I', raw, 0, 5, 0, 0, sections, table, 0, 0, 3, 0, middle, start, 8 * imports)
    if imports > 1:
        struct.pack_into('>II', raw, table + 8, 0x300 | 1, 0x40)
    else:
        for i in range(1, sections):
            struct.pack_into('>II', raw, table + 8 * i, 4 | (i == 1), len(raw) - 4)
    for i in range(imports):
        struct.pack_into('>II', raw, start + 8 * i, 5, middle)
    for at in range(middle, len(raw) - 8, 8):
        struct.pack_into('>HBBI', raw, at, 0, rel_link.R_DOLPHIN_NOP, 0, 0)
    struct.pack_into('>HBBI', raw, len(raw) - 8, 0, rel_link.R_DOLPHIN_END, 0, 0)
    return bytes(raw)


def crowded_cvm(folders, sectors, name=b'F%05d'):
    """A .cvm whose folders all name the same sectors full of files (each begins one sector later)."""
    def record(lba, size, flags, text):
        rec = bytearray(33) + text + (b'' if len(text) % 2 else b'\0')
        rec[0], rec[25], rec[32] = len(rec), flags, len(text)
        struct.pack_into('<I', rec, 2, lba)
        struct.pack_into('<I', rec, 10, size)
        return bytes(rec)

    def lists(records):
        """The records in sectors: none crosses from one into the next."""
        out = bytearray()
        for rec in records:
            if len(out) % 2048 + len(rec) > 2048:
                out += bytes(-len(out) % 2048)
            out += rec
        return bytes(out + bytes(-len(out) % 2048))
    first = 17 + len(lists(record(0, 0, 2, b'D%05d' % k) for k in range(folders))) // 2048
    root = lists(record(first + k, sectors * 2048, 2, b'D%05d' % k) for k in range(folders))
    one = lists([record(17, 64, 0, name % k) for k in range(2048 // len(record(0, 0, 0, name % 0)))])
    pvd = bytearray(2048)
    pvd[:6] = b'\x01CD001'
    pvd[156:156 + 34] = record(17, len(root), 2, b'\0')
    return bytes(16 * 2048) + bytes(pvd) + root + one * (sectors + folders)


class Region:
    """An installed release, as far as tools/rel_modules.py asks."""
    game_id = 'GZZE01'

    def __init__(self, folder):
        self.folder, self.recipe, self.one = folder, [], None

    def data_dir(self):
        return os.path.join(self.folder, 'install')

    def base_dol(self):
        return os.path.join(self.data_dir(), 'sys', 'main.dol')

    def module(self):
        return self.one

    def recipe_modules(self):
        return self.recipe

    def out(self, *names):
        return os.path.join(self.folder, 'out', *names)


class OneByOne:
    """tools/pool.py's pool, without other processes (they wouldn't know the made-up release)."""
    def __init__(self, _):
        pass

    def __enter__(self):
        return self

    def __exit__(self, *_):
        return False

    def imap(self, fn, items):
        return map(fn, items)


class Build(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.region = Region(folder.name)
        os.makedirs(self.region.data_dir())
        self.config = {}
        for patch in (unittest.mock.patch.object(regions, 'by_id', lambda _: self.region),
                      unittest.mock.patch.object(patch_sites, 'load', lambda _: {}),
                      unittest.mock.patch.object(patch_sites, 'module_entries', lambda _: {}),
                      unittest.mock.patch.object(patch_sites, 'module_data', lambda: {}),
                      unittest.mock.patch.object(rel_modules, 'process_pool', OneByOne),
                      unittest.mock.patch.object(game_config, 'CONFIG', self.config)):
            patch.start()
            self.addCleanup(patch.stop)

    def install(self, files):
        for name, data in files.items():
            path = os.path.join(self.region.data_dir(), *name.split('/'))
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, 'wb') as f:
                f.write(data)

    def build(self):
        """Runs the tool: {module name: the number its code holds}, and its lines by file."""
        said = io.StringIO()
        rel_modules._disc_archive.cache_clear()
        with contextlib.redirect_stdout(said), unittest.mock.patch.object(sys, 'argv', ['rel_modules.py', 'GZZE01']):
            rel_modules.main()
        lines = {}
        for line in said.getvalue().splitlines():
            _, path, what = (line.split(': ', 2) + ['', ''])[:3]
            lines[path] = what
        with open(self.region.out('relmods', 'index.json')) as f:
            names = json.load(f)
        found = {}
        for name in names:
            with open(self.region.out('relmods', name, 'image.bin'), 'rb') as f:
                found[name] = struct.unpack('>I', f.read()[-8:-4])[0] & 0xFFFF
        self.assertEqual(len(found), len(names), names)
        return found, lines


class Names(Build):
    def test_a_named_and_an_unnamed_file_of_one_name(self):
        self.install({'files/rel/main.rel': module(1), 'files/rel/main.bin': module(2, 40),
                      'files/x.cvm': make_cvm({'A.REL': module(3), 'A.BIN': module(4)}),
                      'files/rel/a.bin': module(5)})
        found, _ = self.build()
        self.assertEqual(sorted(found.values()), [1, 2, 3, 4, 5])
        self.assertEqual(found['main'], 1)          # the name recipes know it by
        self.assertEqual(len({n.lower() for n in found}), 5)
        self.assertEqual(self.build()[0], found)    # the same names in the next build

    def test_names_stay_what_they_were(self):
        for files, names in (
                (['files/rel/a.rel', 'files/rel/b.rel.szs', 'files/m.rel.LZ'], ['a', 'b', 'm']),
                (['files/x/a.rel', 'files/y/a.rel', 'files/b.rel'], ['files_x_a', 'files_y_a', 'b']),
                (['files/a.rel', 'sd/common2.pac:18'], ['a', 'common2_18']),
                (['files/rels.arc:d/a.rel', 'files/rels.arc:d/b.rel'], ['a', 'b']),
                (['files/z.tgc>rels/a.rel', 'files/z.tgc>RELS.arc:b.rel'], ['a', 'b']),
                (['files/RSO/a.rso', 'files/b.rel'], ['a', 'b']),
                (['files/Image2.cvm:_MAIN.REL'], ['_MAIN'])):
            self.assertEqual(rel_modules.module_names(files), names)
            # a file nobody named as a module never takes a name from one that is
            more = files + [f.rsplit('.', 1)[0] + '.dat' for f in files if '.cvm' not in f and ':' not in f and '>' not in f]
            self.assertEqual(rel_modules.module_names(more)[:len(files)], names)

    def test_no_two_names_share_a_folder_or_an_identifier(self):
        files = ['files/a.rel', 'files/a.rel.szs', 'files/a.rel.LZ', 'files/rel/A.dat', 'files/rel/a.bin', 'files/rel/a.dat',
                 'files/x.cvm:A.DAT', 'files/x.cvm:a.dat', 'files/x.cvm:D/A.DAT', 'files/m-1.rel', 'files/m_1.rel',
                 'files/rel/m 1.bin', 'files/B.rel', 'files/d/b.rel']
        names = rel_modules.module_names(files)
        keys = {''.join(c if c.isalnum() else '_' for c in n).lower() for n in names}
        self.assertEqual(len(keys), len(files), names)
        by_file = dict(zip(files, names))
        for seed in range(20):       # whatever order the folders are read in
            mixed = random.Random(seed).sample(files, len(files))
            self.assertEqual(dict(zip(mixed, rel_modules.module_names(mixed))), by_file)
        # (and other files that come or go only matter to those of the same name)
        self.assertEqual(rel_modules.module_names(files + ['files/rel/other.bin'])[:len(files)], names)


    def test_names_windows_cannot_have(self):
        devices = ['CON', 'prn', 'Aux', 'NUL', 'COM1', 'com9', 'LPT1', 'lpt9', 'nul.x', 'NUL .y', 'COM\u00b9', 'CONIN$']
        for name in devices + ['A ', 'A.', 'A . ', ' ', '..', 'x' * 300]:
            for path in (f'files/x.cvm:{name}.REL', f'files/rels.arc:d/{name}.rel', f'files/z.tgc>rels/{name}.rel'):
                for made in (rel_modules.cname(path), rel_modules.long_name(path)):
                    self.assertNotIn(made.split('.')[0].rstrip().upper(), {d.split('.')[0].rstrip().upper() for d in devices}, path)
                    self.assertEqual(made, made.rstrip('. '), path)
                    self.assertTrue(0 < len(made) <= 101, path)
        for name in ('CONFIG', 'aux1', 'null', 'COM', 'com10', 'lpt', 'a.nul', 'My Module', 'x' * 100):    # (these are fine)
            self.assertEqual(rel_modules.cname(f'files/rels.arc:{name}.rel'), name)
        # and the build makes them all, each in a folder of its own
        names = ['NUL', 'nul.x', 'CON', 'AUX', 'COM1', 'A ', 'A', 'A_', 'A.', '_NUL', 'x' * 201, 'x' * 200 + 'y']
        self.install({'files/x.cvm': make_cvm({f'{n}.REL': module(i + 1) for i, n in enumerate(names)}),
                      'files/rels.arc': make_u8({f'd/{n}.rel': module(i + 101) for i, n in enumerate(names)})})
        found, _ = self.build()
        self.assertEqual(sorted(found.values()), [*range(1, len(names) + 1), *range(101, len(names) + 101)])
        self.assertEqual(self.build()[0], found)


class Kept(Build):
    """rel_modules.wanted keeps its answer for the build's other steps, and only while it holds."""
    def looked(self):
        """The files wanted, and whether the install was looked through for them."""
        rel_modules._disc_archive.cache_clear()
        with unittest.mock.patch.object(rel_modules, '_wanted', side_effect=rel_modules._wanted) as look:
            files = rel_modules.wanted_files(self.region)
        self.assertEqual((files, rel_modules.rso_files(self.region)), rel_modules._wanted(self.region))
        return files, look.called

    def test_kept_until_something_changes(self):
        self.install({'files/a.rel': module(1), 'files/rels.arc': make_u8({'d/b.rel': module(2)}), 'files/x.bin': b'x'})
        both = ['files/a.rel', 'files/rels.arc:d/b.rel']
        self.assertEqual(self.looked(), (both, True))
        self.assertEqual(self.looked(), (both, False))
        self.install({'files/rels.arc': make_u8({'d/c.rel': module(2)})})       # (as long as before)
        both[1] = 'files/rels.arc:d/c.rel'
        self.assertEqual(self.looked(), (both, True))
        os.utime(os.path.join(self.region.data_dir(), 'files', 'x.bin'), (1, 1))
        self.assertEqual(self.looked(), (both, True))
        self.install({'files/deep/er/z.rel': module(3)})
        self.assertEqual(self.looked(), ([both[0], 'files/deep/er/z.rel', both[1]], True))
        self.config['relocatable_modules'] = ['files/deep/er']
        self.assertEqual(self.looked(), (['files/deep/er/z.rel', both[1]], True))
        self.config.clear()
        self.assertIn('files/a.rel', self.looked()[0])
        self.region.recipe = [{'file': 'files/a.rel'}]
        self.assertNotIn('files/a.rel', self.looked()[0])
        self.assertFalse(self.looked()[1])
        with unittest.mock.patch.object(rel_modules, 'FINDERS', ('lz.py',)):      # (other scripts)
            self.assertTrue(self.looked()[1])

    def test_a_damaged_answer_is_made_again(self):
        self.install({'files/a.rel': module(1)})
        self.assertTrue(self.looked()[1])
        for text in '', '{', '[]', 'null', '{"key": 1}':
            with open(self.region.out('wanted_modules.json'), 'w') as f:
                f.write(text)
            self.assertEqual(self.looked(), (['files/a.rel'], True))
        self.assertFalse(self.looked()[1])

    def test_not_kept_when_a_file_could_not_be_read(self):
        self.install({'files/a.rel': module(1), 'files/rels.arc': make_u8({'d/b.rel': module(2)})})
        with unittest.mock.patch.object(rel_modules, '_disc_archive', side_effect=PermissionError('in use')):
            self.assertEqual(rel_modules.wanted_files(self.region), ['files/a.rel'])
        self.assertEqual(self.looked(), (['files/a.rel', 'files/rels.arc:d/b.rel'], True))


class Taken(Build):
    def test_a_recipe_that_names_its_modules_knows_better(self):
        self.install({'files/rel/main.rel': module(1), 'files/rel/main.bin': module(2), 'files/other.rel': module(3)})
        self.assertEqual(sorted(self.build()[0].values()), [1, 2, 3])
        self.config['relocatable_modules'] = ['files/rel']
        self.assertEqual(sorted(self.build()[0].values()), [1])
        self.config.clear()
        self.region.one = {'file': 'files/other.rel'}
        self.assertEqual(sorted(self.build()[0].values()), [1])
        self.region.one, self.region.recipe = None, [{'file': 'files/rel/main.bin'}]
        self.assertEqual(sorted(self.build()[0].values()), [1, 3])

    def test_the_kept_answer_goes_with_the_sizes(self):
        self.install({'files/rel/main.bin': bytes(3000), 'files/a.rel': module(1)})
        self.assertEqual(sorted(self.build()[0].values()), [1])
        self.install({'files/rel/main.bin': module(2)})
        self.assertEqual(sorted(self.build()[0].values()), [1, 2])

    def test_what_looks_like_a_module(self):
        good = module(1)
        size = len(good)
        head = lambda raw: rel_modules.is_rel_header(raw[:rel_modules.HEAD], len(raw))      # noqa: E731
        self.assertTrue(head(good))
        for at, value in ((0x04, 0x80001000), (0x08, 0x80001000), (0x0C, 1), (0x10, 0x48), (0x1C, 4), (0x2C, 9), (0x2C, 0),
                          (0x24, size + 1), (0x24, 0), (0x28, size), (0x28, 0)):
            raw = bytearray(good)
            struct.pack_into('>I', raw, at, value)
            self.assertFalse(head(bytes(raw)), hex(at))
        self.assertFalse(head(section(good, 1, size=size)))                # reaches past the end
        self.assertFalse(head(section(good, 1, offset=0x100)))             # nothing is code
        for pack in (yaz0, lz10):
            self.assertTrue(rel_modules._holds_module(pack(good)[:4 * rel_modules.HEAD], len(pack(good))))
            self.assertFalse(rel_modules._holds_module(pack(section(good, 1, size=0xF0000000))[:4 * rel_modules.HEAD], 9999))
        self.assertFalse(rel_modules._holds_module(yaz0(good, says=0xFFFFFFF0)[:4 * rel_modules.HEAD], 9999))
        with unittest.mock.patch.object(rel_modules, 'MODULE_SIZE_LIMIT', size - 1):
            self.install({'files/rel/main.bin': good})
            self.assertEqual(rel_modules.unnamed_modules(self.region.data_dir(), []), [])


class Damage(Build):
    def test_cut_and_changed_files_never_end_the_build(self):
        rnd = random.Random(97)
        kinds = {'files/b.rel': module(2), 'files/b.rel.szs': yaz0(module(2)), 'files/b.rel.LZ': lz10(module(2)),
                 'files/rel/b.bin': module(2), 'files/rel/c.bin': yaz0(module(2)), 'files/rel/d.bin': lz10(module(2)),
                 'files/x.cvm': make_cvm({'B.REL': module(2)}), 'files/rels.arc': make_u8({'r/b.rel': yaz0(module(2))})}
        self.config['module_archives'] = ['files/common.pac']
        pac = lz10(b'ARC\0' + struct.pack('>HH', 0x0101, 1) + bytes(500))
        for name, whole in kinds.items():
            for n in range(60):
                data = bytearray(whole)
                if n % 4 == 0:
                    data = data[:rnd.randrange(len(data))]
                else:
                    low = 16 * 2048 if name.endswith('.cvm') else 0
                    for _ in range(rnd.randint(1, 3)):
                        data[rnd.randrange(low, len(data))] = rnd.getrandbits(8)
                self.install({'files/good.rel': module(1), 'files/common.pac': pac[:rnd.randrange(len(pac))], name: bytes(data)})
                try:
                    found, _ = self.build()
                except Exception as e:
                    raise AssertionError(f'{name}, try {n}: the build ends with {e!r}') from e
                self.assertEqual(found['good'], 1)
            os.remove(os.path.join(self.region.data_dir(), *name.split('/')))

    def test_a_packed_module_cut_short_is_named_and_left_out(self):
        self.install({'files/good.rel': module(1), 'files/b.rel.szs': yaz0(module(2))[:-20], 'files/c.rel.LZ': lz10(module(3))[:-20],
                      'files/d.rel.szs': yaz0(module(4), says=0xF0000000)})
        found, lines = self.build()
        self.assertEqual(found, {'good': 1})
        for name in ('files/b.rel.szs', 'files/c.rel.LZ', 'files/d.rel.szs'):
            self.assertIn('not read', lines[name])
        # (more than any console could hold is refused before it is unpacked)
        self.install({'files/e.rel.szs': yaz0(module(5)), 'files/f.rel.LZ': lz10(module(5))})
        with unittest.mock.patch.object(rel_modules, 'MODULE_SIZE_LIMIT', len(module(5)) - 1):
            for name in ('files/e.rel.szs', 'files/f.rel.LZ'):
                with self.assertRaisesRegex(ValueError, 'unpacks to'):
                    rel_modules.read_file(self.region.data_dir(), name)

    def test_section_tables_no_module_has(self):
        good = module(1)
        size = len(good)
        for raw in (section(good, 1, size=0xF0000000), section(good, 2, offset=0xE0000001, size=32), section(good, 1, size=size),
                    section(good, 2, offset=1), section(good, 1, offset=0x103, size=8)):
            with self.assertRaises(ValueError):
                rel_modules.link_any('a.rel', raw)
        # (a relocation into the .bss)
        with self.assertRaises(ValueError):
            rel_link.apply_reloc([0x81000000, 32, False, None], 0, rel_link.R_PPC_REL24, 0, 0)
        self.install({'files/a.rel': section(good, 1, size=0xF0000000), 'files/b.rel': good})
        self.assertEqual(self.build()[0], {'b': 1})

    def test_sections_that_share_the_file(self):
        # (64 sections of a whole 32 MB file would be 2 GB)
        for name in 'files/a.rel', 'files/rel/a.bin':
            self.install({name: crowded(sections=64), 'files/b.rel': module(2)})
            found, lines = self.build()
            self.assertEqual(found, {'b': 2})
            self.assertIn('longer than the file', lines[name])
            os.remove(os.path.join(self.region.data_dir(), *name.split('/')))
        for link in (lambda raw: rel_modules.link_any('a.rel', raw), lambda raw: rel_link.link(raw, 0x80800000, 0x80900000)):
            with self.assertRaisesRegex(ValueError, 'longer than the file'):
                link(crowded(sections=3))
            many = bytearray(crowded())
            struct.pack_into('>I', many, 0x0C, 257)      # (a relocation can't name the last one)
            with self.assertRaisesRegex(ValueError, '257 sections'):
                link(bytes(many))
        rso = bytearray(0x400)
        struct.pack_into('>7I', rso, 0, 0, 0, 3, 0x58, 0, 0, 1)
        rso[0x20] = 1
        for i in 1, 2:
            struct.pack_into('>II', rso, 0x58 + 8 * i, 4, len(rso) - 4)
        with self.assertRaisesRegex(ValueError, 'longer than the file'):
            rel_modules.link_any('a.rso', bytes(rso))

    def test_imports_that_share_a_relocation_list(self):
        # (read for each import, a list of half a megabyte would be read 65,000 times)
        self.install({'files/a.rel': crowded(imports=1900), 'files/rel/c.bin': crowded(imports=1901), 'files/b.rel': module(2)})
        found, lines = self.build()
        self.assertEqual(found, {'b': 2})
        for name in 'files/a.rel', 'files/rel/c.bin':
            self.assertIn('relocation lists are longer', lines[name])
        with self.assertRaisesRegex(ValueError, 'relocation lists are longer'):
            rel_link.link(crowded(imports=1900), 0x80800000, 0x80900000)

    def test_folders_that_share_their_lists(self):
        # each folder is far below the limit, all together are not: by their lists, then by long paths
        for archive in crowded_cvm(40, 256), crowded_cvm(100, 60, b'%0180d'):
            whole = io.BytesIO(archive)
            with self.assertRaisesRegex(ValueError, 'damaged .cvm'):
                cvm._files(whole)
        self.install({'files/x.cvm': archive, 'files/b.rel': module(2)})
        self.assertEqual(self.build()[0], {'b': 2})
        self.assertGreater(len(cvm._files(io.BytesIO(crowded_cvm(20, 20)))), 40)       # (within the limit: read)

    def test_a_module_that_is_damaged_later_leaves_the_list(self):
        self.install({'files/a.rel': module(1), 'files/b.rel': module(2)})
        self.assertEqual(self.build()[0], {'a': 1, 'b': 2})
        self.install({'files/b.rel': module(2)[:100]})
        self.assertEqual(self.build()[0], {'a': 1})


class MadeAgain(Build):
    def info(self, **changes):
        """a's info.json, changed (None: the entry goes)."""
        path = self.region.out('relmods', 'a', 'info.json')
        with open(path) as f:
            info = json.load(f)
        for key, value in changes.items():
            info.pop(key) if value is None else info.update({key: value})
        with open(path, 'w') as f:
            json.dump(info, f)
        return path

    def test_an_update_makes_every_module_again_once(self):
        self.install({'files/a.rel': module(1)})
        self.build()
        self.assertEqual(self.build()[1]['files/a.rel'], 'up to date')
        self.info(version=6, analysis=None)                    # as the versions before this one left it
        self.assertIn('functions', self.build()[1]['files/a.rel'])
        self.assertEqual(self.build()[1]['files/a.rel'], 'up to date')
        with unittest.mock.patch.object(analyze, 'VERSION', analyze.VERSION + 1):      # a newer finder
            self.assertIn('functions', self.build()[1]['files/a.rel'])
            self.assertEqual(self.build()[1]['files/a.rel'], 'up to date')

    def test_a_cut_off_info_file_is_made_again(self):
        self.install({'files/a.rel': module(1)})
        self.build()
        path = self.info()
        with open(path, 'rb') as f:
            whole = f.read()
        for data in (b'', whole[:len(whole) // 2], b'[]'):
            with open(path, 'wb') as f:
                f.write(data)
            self.assertIn('functions', self.build()[1]['files/a.rel'])
        with open(self.region.out('relmods', 'dol_calls.json'), 'w') as f:
            f.write('[1, ')
        self.build()
        with open(self.region.out('relmods', 'dol_calls.json')) as f:
            self.assertIsInstance(json.load(f), list)

    def test_a_recipes_own_module_too(self):
        with contextlib.redirect_stdout(io.StringIO()):
            modules.write_module(self.region, 0x81000000, struct.pack('>2I', 0x38600001, BLR), [], {'source': 'recipe'},
                                 self.region.out('modules', 'a'))
        path = self.region.out('modules', 'a', 'info.json')
        with open(path) as f:
            whole = f.read()
        info = json.loads(whole)
        code_hash = f'{info["hash"]:016X}'
        self.assertTrue(modules.is_current(path, code_hash))
        self.assertFalse(modules.is_current(path, '0' * 16))
        with unittest.mock.patch.object(analyze, 'VERSION', analyze.VERSION + 1):
            self.assertFalse(modules.is_current(path, code_hash))
        for text in ('', whole[:-9], '[]', json.dumps({k: v for k, v in info.items() if k != 'analysis'}),
                     json.dumps(dict(info, source='dump'))):
            with open(path, 'w') as f:
                f.write(text)
            self.assertFalse(modules.is_current(path, code_hash))
        self.assertFalse(modules.is_current(path + 'x', code_hash))


if __name__ == '__main__':
    unittest.main()
