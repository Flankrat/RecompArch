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
