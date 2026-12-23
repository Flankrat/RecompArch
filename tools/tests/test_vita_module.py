# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/vita: opening Vita files, refusing encrypted ones, relocation, imports and exports.

Every file is made here from scratch; no console or game file is involved.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import importlib.util
import io
import os
import random
import shutil
import struct
import sys
import tempfile
import unittest
import zipfile
import zlib
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(TOOLS, 'vita'))
import container   # noqa: E402
import module   # noqa: E402
import relocations as rel   # noqa: E402
from container import (ENCRYPTED, ET_SCE_EXEC, ET_SCE_RELEXEC, PT_LOAD, PT_SCE_RELA, BadFile, Refused,   # noqa: E402
                       find_games, open_package, read_program, read_sfo)

# (under a name of its own: tools/ps3 has a survey.py too, and Python keeps one module per name)
_spec = importlib.util.spec_from_file_location('vita_survey', os.path.join(TOOLS, 'vita', 'survey.py'))
survey = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(survey)

CODE, DATA = 0x81000000, 0x81010000


def elf_header(kind, count, entry, phoff=52):
    return (b'\x7fELF\1\1\1' + bytes(9) + struct.pack('<HHIIIIIHHHHHH', kind, 40, 1, entry, phoff, 0, 0x05000000, 52, 32, count, 0, 0, 0))


def make_elf(segments, entry, kind=ET_SCE_RELEXEC):
    """segments: [(type, vaddr, flags, memsize, bytes)]"""
    out, heads = b'', b''
    start = 52 + 32 * len(segments)
    for ptype, vaddr, flags, memsize, data in segments:
        heads += struct.pack('<8I', ptype, start + len(out), vaddr, 0, len(data), memsize, flags, 16)
        out += data
    return elf_header(kind, len(segments), entry) + heads + out


def make_self(elf, packed=False, secrecy=2):
    """Wrap an ELF the way homebrew tools do."""
    count, = struct.unpack_from('<H', elf, 44)
    heads = [struct.unpack_from('<8I', elf, 52 + 32 * n) for n in range(count)]
    table_at = 0x100 + 32 * count
    out, table = b'', b''
    for _, offset, _, _, size, _, _, _ in heads:
        body = elf[offset:offset + size]
        body = zlib.compress(body) if packed else body
        table += struct.pack('<4Q', 0x1000 + len(out), len(body), 2 if packed else 1, secrecy)
        out += body
    top = b'SCE\0' + struct.pack('<IHHI', 3, 0xC0, 1, 0x600) + struct.pack('<QQQQQ', 0x1000, len(elf), 0, 0, 4)
    top += struct.pack('<QQQQQ', 0x80, 0xA0, 0x100, 0, table_at)
    return (top.ljust(0xA0, b'\0') + elf[:52]).ljust(0x100, b'\0') + (elf[52:52 + 32 * count] + table).ljust(0xF00, b'\0') + out


def make_code(import_size=0x34):
    """A code segment: module information at 0x100, tables behind it. One library function exported,
    two functions imported from TestLib. Pointers inside need relocation: returned as a list."""
    seg, pointers = bytearray(0x400), []

    def put(at, fmt, *values):
        struct.pack_into(fmt, seg, at, *values)

    def pointer(at, offset):
        put(at, '<I', CODE + offset)
        pointers.append((at, offset))

    seg[0x300:0x308], seg[0x310:0x31A] = b'TestLib\0', b'TestOffer\0'
    put(0x100, '<HH27sB11I', 0, 0x101, b'test_module', 0, 0, 0x160, 0x1A0, 0x1A0, 0x1A0 + import_size, 0x1234, 0, 0, 0, 0xFFFFFFFF, 0xFFFFFFFF)
    # exports: the program's own entry points (no name), then a library
    put(0x160, '<4H4I', 0x20, 0, 0x8000, 1, 0, 0, 0, 0)
    pointer(0x178, 0x200)
    pointer(0x17C, 0x204)
    put(0x200, '<I', module.START)
    pointer(0x204, 0x11)
    put(0x180, '<4H4I', 0x20, 1, 1, 1, 0, 0, 0xABCD, 0)
    pointer(0x194, 0x310)
    pointer(0x198, 0x208)
    pointer(0x19C, 0x20C)
    put(0x208, '<I', 0x5555)
    pointer(0x20C, 0x21)
    put(0x1A0, '<6H', import_size, 1, 0, 2, 0, 0)
    if import_size == 0x34:
        put(0x1AC, '<II', 0, 0x7777)
        pointer(0x1B4, 0x300)
        pointer(0x1BC, 0x220)
        pointer(0x1C0, 0x228)
    else:
        put(0x1AC, '<I', 0x7777)
        pointer(0x1B0, 0x300)
        pointer(0x1B4, 0x220)
        pointer(0x1B8, 0x228)
    put(0x220, '<II', 0xAAAA, 0xBBBB)
    pointer(0x228, 0x80)
    pointer(0x22C, 0x90)
    return bytes(seg), pointers


def long_entry(kind, seg, offset, to, to_offset, kind2=0, gap=0):
    return struct.pack('<III', to << 4 | kind << 8 | seg << 16 | kind2 << 20 | gap << 28, to_offset, offset)


def make_program(import_size=0x34, data=b'', extra=b''):
    code, pointers = make_code(import_size)
    table = b''.join(long_entry(rel.ABS32, 0, at, 0, to) for at, to in pointers) + extra
    return make_elf([(PT_LOAD, CODE, 5, len(code), code), (PT_LOAD, DATA, 6, max(len(data), 16) + 64, data),
                     (PT_SCE_RELA, 0, 0, 0, table)], 0x100)


def make_sfo(**values):
    names, bodies, index = b'', b'', b''
    for name, value in values.items():
        raw = value.to_bytes(4, 'little') if isinstance(value, int) else value.encode() + b'\0'
        index += struct.pack('<HHIII', len(names), 0x404 if isinstance(value, int) else 0x204, len(raw), len(raw), len(bodies))
        names += name.encode() + b'\0'
        bodies += raw
    keys = 20 + len(index)
    return struct.pack('<4sIIII', b'\0PSF', 0x101, keys, keys + len(names), len(values)) + index + names + bodies


class ProgramTest(unittest.TestCase):
    def check(self, m, base):
        self.assertEqual(m.name, 'test_module')
        self.assertEqual(m.start, base + 0x11)
        self.assertEqual([(e.library, e.nid, e.address) for e in m.exports],
                         [('', module.START, base + 0x11), ('TestOffer', 0x5555, base + 0x21)])
        self.assertEqual([tuple(i) for i in m.imports],
                         [('TestLib', 0x7777, 0xAAAA, base + 0x80), ('TestLib', 0x7777, 0xBBBB, base + 0x90)])
        self.assertEqual(m.import_at(base + 0x90).nid, 0xBBBB)
        self.assertIsNone(m.import_at(base + 0x94))
        self.assertEqual(m.entries(), [base + 0x11, base + 0x21])

    def test_every_wrapping(self):
        for size in (0x34, 0x24):
            elf = make_program(size)
            for data in (elf, make_self(elf), make_self(elf, packed=True)):
                self.check(module.Module(read_program(data)), CODE)

    def test_loads_elsewhere(self):
        self.check(module.Module(read_program(make_program()), base=0x92340000), 0x92340000)

    def test_fixed_addresses(self):
        code, _ = make_code()
        elf = make_elf([(PT_LOAD, CODE, 5, len(code), code)], 0x100, ET_SCE_EXEC)
        self.check(module.Module(read_program(elf)), CODE)
        with self.assertRaises(ValueError):
            module.Module(read_program(elf), base=0x90000000)

    def test_memory_is_zeroed(self):
        m = module.Module(read_program(make_program(data=b'abcd')))
        self.assertEqual(m.read(DATA, 8), b'abcd\0\0\0\0')
        with self.assertRaises(BadFile):
            m.read(DATA + 0x1000, 4)


class RefusalTest(unittest.TestCase):
    def refused(self, call, *args):
        with self.assertRaises(Refused) as caught:
            call(*args)
        self.assertEqual(str(caught.exception), ENCRYPTED)

    def test_encrypted_segment(self):
        self.refused(read_program, make_self(make_program(), secrecy=1))

    def test_one_encrypted_segment_is_enough(self):
        data = bytearray(make_self(make_program()))
        struct.pack_into('<Q', data, 0x100 + 32 * 3 + 32 * 2 + 24, 1)     # the last segment's entry
        self.refused(read_program, bytes(data))

    def test_packages(self):
        self.refused(read_program, b'\x7fPKG' + bytes(100))
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'x.pkg')
            with open(path, 'wb') as fp:
                fp.write(b'\x7fPKG' + bytes(100))
            self.refused(open_package, path)

    def test_message_gives_no_directions(self):
        for word in ('key', 'decrypt', 'dump', 'tool', 'http'):
            self.assertNotIn(word, ENCRYPTED.lower())


class PackageTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.files = {'eboot.bin': make_self(make_program(), packed=True),
                      'sce_sys/param.sfo': make_sfo(TITLE='A test', TITLE_ID='TEST00001', PARENTAL_LEVEL=3),
                      'sce_module/libtest.suprx': make_self(make_program(0x24)),
                      'data/picture.png': b'\x89PNG...'}

    def vpk(self, **changes):
        path = os.path.join(self.dir, 'game.vpk')
        with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as out:
            for name, data in {**self.files, **changes}.items():
                if data is not None:
                    out.writestr(name, data)
        return path

    def check(self, package):
        self.assertEqual((package.title_id, package.info['TITLE'], package.info['PARENTAL_LEVEL']), ('TEST00001', 'A test', 3))
        self.assertEqual(list(package.libraries), ['sce_module/libtest.suprx'])
        self.assertEqual(module.Module(package.main).name, 'test_module')

    def test_vpk(self):
        self.check(open_package(self.vpk()))

    def test_folder(self):
        self.check(open_package(self.folder('game', self.files)))

    def folder(self, top, files):
        for name, data in files.items():
            path = os.path.join(self.dir, *top.split('/'), *name.split('/'))
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, 'wb') as fp:
                fp.write(data)
        return os.path.join(self.dir, *top.split('/'))

    def state(self, path):
        game, = find_games(path)
        self.addCleanup(game.files.close)
        game.check()
        self.assertEqual(game.package is not None, game.state == 'ready')
        return game.state, game.problem

    def test_only_the_programs_decide(self):
        self.check(open_package(self.vpk(**{'sce_pfs/files.db': b'x'})))       # a leftover says nothing
        locked = make_self(make_program(), secrecy=1)
        for name in ('eboot.bin', 'sce_module/libtest.suprx', 'plugins/other.suprx', 'second.self'):
            self.assertEqual(self.state(self.vpk(**{name: locked})), ('protected', ENCRYPTED), name)

    def test_damage_is_named(self):
        for name, data in (('eboot.bin', b'hello'), ('sce_module/libtest.suprx', make_program()[:200]), ('sce_sys/param.sfo', b'\0PSF')):
            state, problem = self.state(self.vpk(**{name: data}))
            self.assertEqual(state, 'damaged')
            self.assertIn(name.split('/')[-1], problem)

    def test_a_locked_program_counts_before_a_damaged_one(self):
        self.assertEqual(self.state(self.vpk(**{'eboot.bin': b'hello', 'second.self': make_self(make_program(), secrecy=1)}))[0], 'protected')

    def test_one_limit_for_all_programs(self):
        """Five libraries, each within the limit, together beyond it"""
        def library(size, memsize=0):
            return make_self(make_elf([(PT_LOAD, CODE, 5, max(size, memsize), bytes(size))], 0), packed=True)
        plain = make_elf([(PT_LOAD, CODE, 5, 40000, bytes(40000))], 0)
        with mock.patch.object(container, 'MAX_FILE', 200000):
            for what in (library(40000), library(100, 40000), plain, b'no program'.ljust(40000)):
                self.assertNotIn('too large', self.state(self.vpk(**{'a.suprx': what}))[1])
                state, problem = self.state(self.vpk(**{f'{n}.suprx': what for n in range(5)}))
                self.assertEqual(state, 'damaged')
                self.assertRegex(problem, 'too large|larger than')
                state, problem = self.state(self.folder('five', {**self.files, **{f'{n}.suprx': what for n in range(5)}}))
                self.assertRegex(problem, 'too large|larger than')
        state, problem = self.state(self.vpk(**{'sce_sys/param.sfo': make_sfo(TITLE='x' * 70000)}))
        self.assertEqual((state, 'too large' in problem), ('damaged', True))

    def test_a_copy_with_a_foreign_loader(self):
        state, problem = self.state(self.vpk(**{'sce_module/steroid.suprx': make_self(make_program())}))
        self.assertEqual(state, 'incomplete')
        for word in ('key', 'decrypt', 'dump', 'steroid', 'http'):
            self.assertNotIn(word, problem.lower())

    def test_a_folder_opened_by_half(self):
        noise = {f'data/{n}.{kind}': bytes((n * 7 + k) & 255 | 1 for k in range(64)) for n in range(30) for kind in ('gxt', 'png')}
        self.assertEqual(self.state(self.vpk(**noise)), ('protected', ENCRYPTED))
        # a few files with an unusual beginning don't matter
        self.assertEqual(self.state(self.vpk(**{'data/odd.png': b'hello', 'data/empty.gxt': b''}))[0], 'ready')

    def test_several_games(self):
        for name in ('one', 'two/deeper'):
            self.folder('all/' + name, self.files)
        games = find_games(os.path.join(self.dir, 'all'))
        self.assertEqual([g.top for g in games], ['one/', 'two/deeper/'])
        self.assertEqual([g.check().state for g in games], ['ready'] * 2)
        with self.assertRaises(BadFile):
            open_package(os.path.join(self.dir, 'all'))
        path = os.path.join(self.dir, 'two.zip')
        with zipfile.ZipFile(path, 'w') as out:
            for top in ('A Game/', 'Other/'):
                for name, data in self.files.items():
                    out.writestr(top + name, data)
            out.writestr('A Game/tools/eboot.bin', b'inside a game: not another')
        games = find_games(path)
        self.assertEqual([g.top for g in games], ['a game/', 'other/'])
        self.assertEqual([g.check().state for g in games], ['ready'] * 2)
        games[0].files.close()

    def test_update_and_additions(self):
        newer = make_sfo(TITLE='A test', TITLE_ID='TEST00001', PARENTAL_LEVEL=3, APP_VER='01.10')
        self.folder('ux0/app/TEST00001', self.files)
        self.folder('ux0/patch/TEST00001', {'eboot.bin': make_self(make_program(0x24)), 'sce_sys/param.sfo': newer})
        self.folder('ux0/addcont/TEST00001/EXTRA1', {'file': b'x'})
        for start in ('ux0', 'ux0/app', 'ux0/app/TEST00001'):
            game = find_games(os.path.join(self.dir, *start.split('/')))[0].check()
            self.assertEqual(game.state, 'ready', start)
            self.assertEqual((game.package.info['APP_VER'], game.package.updated, game.package.additions), ('01.10', True, ['EXTRA1']))
        with self.assertRaisesRegex(BadFile, 'only an update'):
            find_games(os.path.join(self.dir, 'ux0', 'patch'))

    def test_not_a_program(self):
        with self.assertRaises(BadFile):
            open_package(self.vpk(**{'eboot.bin': None}))
        with self.assertRaises(BadFile):
            open_package(self.vpk(**{'eboot.bin': b'hello'}))
        path = os.path.join(self.dir, 'text.vpk')
        with open(path, 'wb') as fp:
            fp.write(b'hello')
        with self.assertRaises(BadFile):
            open_package(path)

    def test_odd_zips(self):
        """What Python's zip reader answers with an error of its own ends in BadFile too"""
        with open(self.vpk(), 'rb') as fp:
            whole = fp.read()
        entry = whole.index(b'PK\1\2')                      # the list at the end, its first file: eboot.bin
        path = os.path.join(self.dir, 'odd.vpk')
        for what, at, new in (('needs version 9.9', 6, struct.pack('<H', 99)), ('an offset beyond the file', 42, b'\xff\xff\xff\x7f'),
                              ('more extra data than there is', 30, b'\xff\xff')):
            with open(path, 'wb') as fp:
                fp.write(whole[:entry + at] + new + whole[entry + at + len(new):])
            with self.assertRaises(BadFile, msg=what):
                open_package(path)
        for where in (b'PK\3\4', b'PK\1\2'):                 # a name that says it is UTF-8 and isn't, in either list
            data = bytearray(whole)
            at = data.index(where)
            flags = at + (6 if where == b'PK\3\4' else 8)
            data[flags + 1] |= 8
            name = data.index(b'eboot.bin', at)
            data[name:name + 2] = b'\xff\xfe'
            with open(path, 'wb') as fp:
                fp.write(data)
            with self.assertRaises(BadFile):
                open_package(path)

    def test_other_packings(self):
        """LZMA and bzip2: not in a VPK, and not every Python has them. Refused before anything is unpacked"""
        for method in (zipfile.ZIP_BZIP2, zipfile.ZIP_LZMA):
            path = os.path.join(self.dir, 'packed.vpk')
            with open(self.vpk(), 'rb') as fp:
                data = bytearray(fp.read())
            data[data.index(b'PK\1\2') + 10] = method
            with open(path, 'wb') as fp:
                fp.write(data)
            state, problem = self.state(path)
            self.assertEqual(state, 'damaged')
            self.assertIn("eboot.bin is packed in a way RecompArch can't read", problem)

    def test_many_folders(self):
        """A zip of many games takes time by its length, not by the square of it: each looks at its own files only"""
        path = os.path.join(self.dir, 'many.zip')
        with zipfile.ZipFile(path, 'w') as out:
            for n in range(300):
                out.writestr(f'a{n}/eboot.bin', b'')
                out.writestr(f'a{n}/more/eboot.bin', b'')       # (inside a game: not one of its own)
                out.writestr(f'a{n}.txt', b'')
        games = find_games(path)
        self.addCleanup(games[0].files.close)
        self.assertEqual(sorted(g.top for g in games), sorted(f'a{n}/' for n in range(300)))
        self.assertTrue(all(sorted(g.names) == ['eboot.bin', 'more/eboot.bin'] for g in games))

        class Counted(list):
            read = 0

            def __getitem__(self, k):
                out = list.__getitem__(self, k)
                Counted.read += len(out) if isinstance(k, slice) else 1
                return out
        games[0].files.sorted = Counted(games[0].files.sorted)
        for g in games:
            games[0].files.under(g.top)
        self.assertLess(Counted.read, 300 * 40)

    def test_command_line(self):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            self.assertEqual(module.main([self.vpk()]), 0)
            self.assertEqual(module.main([self.vpk(**{'eboot.bin': make_self(make_program(), secrecy=1)})]), 1)
        self.assertIn('needs TestLib: 2', out.getvalue())
        self.assertEqual(err.getvalue().strip(), ENCRYPTED)


class SurveyTest(unittest.TestCase):
    TABLE = {0xAAAA: survey.Function('ScePgf', 'lacking', 'scePgfOne'), 0xBBBB: survey.Function('SceCtrl', 'covered', 'sceCtrlTwo')}

    def survey(self, table, *more):
        return survey.Survey([module.Module(read_program(p)) for p in (make_program(), *more)], table)

    def test_states(self):
        s = self.survey(self.TABLE)
        self.assertEqual(s.count(), {'covered': 1, 'inside': 0, 'lacking': 1, 'empty': 0, 'unknown': 0})
        self.assertEqual(s.player_line(), 'lacks: fonts')
        self.assertIn('scePgfOne', s.missing()[0])
        self.assertEqual(self.survey({}).count()['unknown'], 2)
        self.assertEqual(self.survey({}).player_line(), 'nothing missing is known')

    def test_the_games_own_libraries_come_first(self):
        # a library that offers one of the two functions the program asks for (same library and function number)
        code, pointers = make_code()
        code = bytearray(code)
        struct.pack_into('<I', code, 0x190, 0x7777)
        struct.pack_into('<I', code, 0x208, 0xAAAA)
        table = b''.join(long_entry(rel.ABS32, 0, at, 0, to) for at, to in pointers)
        library = make_elf([(PT_LOAD, CODE, 5, len(code), bytes(code)), (PT_SCE_RELA, 0, 0, 0, table)], 0x100)
        self.assertEqual(self.survey(self.TABLE, library).count(), {'covered': 1, 'inside': 1, 'lacking': 0, 'empty': 0, 'unknown': 0})

    def test_the_list(self):
        table = survey.load_table()
        names = {f.name: f for f in table.values()}
        self.assertGreater(len(table), 5000)
        self.assertEqual({f.state for f in table.values()}, {'covered', 'lacking', 'empty'})
        self.assertEqual(names['sceKernelGetThreadId'].state, 'covered')
        self.assertEqual(names['sceFontFindFont'].state, 'lacking')

    def test_sources(self):
        with tempfile.TemporaryDirectory() as folder:
            with open(os.path.join(folder, 'a.c'), 'w') as fp:
                fp.write('int main() { sceKernelGetThreadId(); sceKernelGetThreadId(); mine(); sceNoSuchThing(); }')
            lines, names, count = survey.survey_sources([folder], survey.load_table())
        self.assertEqual((names, dict(count)), ({'sceKernelGetThreadId'}, {'covered': 1}))


class DamageTest(unittest.TestCase):
    """Whatever the bytes are, the answer is a program or a BadFile / Refused."""

    def try_all(self, data):
        try:
            module.Module(read_program(data))
        except (BadFile, Refused):
            return 1
        return 0

    def test_cut_short(self):
        for data in (make_program(), make_self(make_program(), packed=True)):
            for size in range(0, len(data), 7):
                self.try_all(data[:size])

    def test_random_damage(self):
        rng = random.Random(1)
        good, bad = [make_program(), make_self(make_program(0x24)), make_self(make_program(), packed=True)], 0
        for n in range(6000):
            data = bytearray(good[n % 3])
            for _ in range(rng.randint(1, 4)):
                at = rng.randrange(len(data) if rng.random() < .5 else 0x200)
                data[at] = rng.choice((0, 1, 0x7F, 0x80, 0xFF, rng.getrandbits(8)))
            bad += self.try_all(bytes(data))
        self.assertGreater(bad, 500)

    def test_a_packed_segment_of_another_size(self):
        """Its table says 4 bytes more or less than come out"""
        good = make_self(make_program(), packed=True)
        size_at = 0x100 + 16                            # the first segment's size in the file, in the ELF's own table
        size, = struct.unpack_from('<I', good, size_at)
        read_program(good)
        for other in (size + 4, size - 4):
            data = bytearray(good)
            struct.pack_into('<I', data, size_at, other)
            if other > size:
                struct.pack_into('<I', data, size_at + 4, other)        # (and in memory: no smaller than in the file)
                with self.assertRaisesRegex(BadFile, 'unpacked'):
                    read_program(bytes(data))
            else:
                self.assertEqual(len(read_program(bytes(data)).segments[0].data), other)    # (never more than announced)

    def test_unpacks_no_more_than_announced(self):
        elf = make_elf([(PT_LOAD, CODE, 5, 0x400, make_code()[0])], 0x100, ET_SCE_EXEC)
        data = bytearray(make_self(elf))
        bomb = zlib.compress(bytes(64 << 20))
        struct.pack_into('<4Q', data, 0x120, 0x1000, len(bomb), 2, 2)
        program = read_program(bytes(data[:0x1000]) + bomb)
        self.assertEqual(len(program.segments[0].data), 0x400)

    def test_sfo(self):
        good = make_sfo(TITLE='x')
        self.assertEqual(read_sfo(good), {'TITLE': 'x'})
        for size in range(len(good)):
            with self.assertRaises(BadFile):
                read_sfo(good[:size])
        # many values that are all the same bytes
        many = struct.pack('<4sIIII', b'\0PSF', 0x101, 20 + 16 * 100, 20 + 16 * 100, 100) + struct.pack('<HHIII', 0, 0x204, 1000, 1000, 0) * 100
        with self.assertRaisesRegex(BadFile, 'larger than the file'):
            read_sfo(many + b'x' * 1000)

    def tables(self, counts, exports=False, size=0x80000):
        """A program whose tables, one per count, all name the functions at the same place in its memory"""
        step = 0x20 if exports else 0x24
        head = struct.pack('<HH27sB11I', 0, 0, b'x', 0, 0, *((76, 76 + step * len(counts), 0, 0) if exports else (0, 0, 76, 76 + step * len(counts))),
                           0, 0, 0, 0, 0, 0)
        for count in counts:
            head += (struct.pack('<4H6I', step, 0, 0, count, 0, 0, 0, 0, CODE, CODE) if exports else
                     struct.pack('<6H6I', step, 0, 0, count, 0, 0, 0, 0, CODE, CODE, 0, 0))
        return read_program(make_elf([(PT_LOAD, CODE, 5, 0x80000, head.ljust(size, b'\0'))], 0, ET_SCE_EXEC))

    def test_tables_that_name_the_same_functions(self):
        for exports in (False, True):
            m = module.Module(self.tables([30000, 30000], exports))
            self.assertEqual(len(m.exports if exports else m.imports), 60000)
            with self.assertRaisesRegex(BadFile, 'more functions'):         # each fits, together they are too many
                module.Module(self.tables([30000] * 3, exports))
            with self.assertRaisesRegex(BadFile, 'more functions'):         # more than so short a file can hold
                module.Module(self.tables([100] * 3, exports, 0x800))

    def test_lists_that_name_the_same_places(self):
        """14 places in every 4 bytes, all in the same few words"""
        table = long_entry(rel.ABS32, 0, 0, 0, 0) + struct.pack('<I', 9 | 1 << 30) * 50
        def program(lists):
            code = make_code()[0]
            return read_program(make_elf([(PT_LOAD, CODE, 5, len(code), code)] + [(PT_SCE_RELA, 0, 0, 0, table)] * lists, 0x100))
        parts = [(CODE, bytes(0x400), 0x400)]
        self.assertEqual(len(rel.read(table, parts)), 701)
        with self.assertRaisesRegex(rel.BadRelocation, 'more places'):
            rel.read(table * 2, parts)
        with self.assertRaisesRegex(BadFile, 'more places'):                # two lists count together
            module.Module(program(2))
        with mock.patch.object(rel, 'MOST', 700), self.assertRaisesRegex(rel.BadRelocation, 'more places'):
            rel.read(table, parts)


class RelocationTest(unittest.TestCase):
    """Each packed form, and each kind of word."""
    PARTS = [(CODE, bytes(0x200), 0x200), (DATA, bytes(0x100), 0x200)]

    def test_long_and_middle_forms(self):
        table = long_entry(rel.THM_MOVW, 0, 0x10, 1, 0x44, rel.THM_MOVT, 2)
        table += struct.pack('<II', 1 | 1 << 4 | rel.ABS32 << 8 | 0 << 16 | 0x30 << 20, 0x55 << 10)
        table += struct.pack('<II', 2 | 0 << 4 | rel.ABS32 << 8 | 0x8 << 16, 0x66)
        table += struct.pack('<II', 3 | 1 << 4 | 1 << 8 | 0x10 << 9 | 4 << 27, 0x77)
        self.assertEqual([(r.kind, r.segment, r.offset, r.to_segment, r.to_offset) for r in rel.read(table, self.PARTS)], [
            (rel.THM_MOVW, 0, 0x10, 1, 0x44), (rel.THM_MOVT, 0, 0x14, 1, 0x44), (rel.ABS32, 0, 0x30, 1, 0x55),
            (rel.ABS32, 0, 0x38, 0, 0x66), (rel.THM_MOVW, 0, 0x48, 1, 0x77), (rel.THM_MOVT, 0, 0x4C, 1, 0x77)])

    def test_repeating_forms(self):
        table = long_entry(rel.THM_MOVW, 0, 0, 1, 0x44, rel.THM_MOVT, 2)
        table += struct.pack('<I', 4 | 0x20 << 4 | 4 << 27)
        table += struct.pack('<I', 5 | 8 << 4 | 4 << 13 | 0x10 << 18 | 6 << 27)
        got = [(r.kind, r.offset, r.to_offset) for r in rel.read(table, self.PARTS)][2:]
        self.assertEqual(got, [(rel.THM_MOVW, 0x20, 0x44), (rel.THM_MOVT, 0x24, 0x44), (rel.THM_MOVW, 0x28, 0x44),
                               (rel.THM_MOVT, 0x2C, 0x44), (rel.THM_MOVW, 0x38, 0x44), (rel.THM_MOVT, 0x3E, 0x44)])

    def test_forms_that_read_the_word(self):
        words = bytearray(0x200)
        struct.pack_into('<I', words, 0x40, DATA + 0x150)       # beyond the file's bytes, inside its memory
        struct.pack_into('<I', words, 0x44, CODE + 0x11)
        struct.pack_into('<I', words, 0x4C, 0x1234)             # not an address at all
        parts = [(CODE, bytes(words), 0x200), self.PARTS[1]]
        table = long_entry(rel.ABS32, 0, 0, 0, 0) + struct.pack('<II', 6 | 0x40 << 4, 7 | 1 << 4 | 2 << 11)
        got = [(r.offset, r.to_segment, r.to_offset) for r in rel.read(table, parts)][1:]
        self.assertEqual(got, [(0x40, 1, 0x150), (0x44, 0, 0x11), (0x4C, rel.NO_SEGMENT, 0x1234)])
        for form, width in ((8, 4), (9, 2)):
            table = long_entry(rel.ABS32, 0, 0x3C, 0, 0) + struct.pack('<I', form | 1 << 4 | 1 << 4 + width)
            self.assertEqual([r.offset for r in rel.read(table, parts)], [0x3C, 0x40, 0x44])

    def test_damaged_lists(self):
        for table in (b'\x0a\0\0\0', b'\0\0\0\0', struct.pack('<I', 6 | 0x300 << 4)):
            with self.assertRaises(rel.BadRelocation):
                rel.read(table, self.PARTS)
        for r in (rel.Relocation(rel.ABS32, 0, 0x1FE, 0, 0), rel.Relocation(rel.ABS32, 5, 0, 0, 0),
                  rel.Relocation(rel.ABS32, 0, 0, 7, 0), rel.Relocation(99, 0, 0, 0, 0)):
            with self.assertRaises(rel.BadRelocation):
                rel.apply([r], [bytearray(0x200)], [CODE])

    def word(self, kind, before, to_offset, at=0x20):
        data = bytearray(0x200)
        data[at:at + 4] = before
        rel.apply([rel.Relocation(kind, 0, at, 0, to_offset)], [data], [0x90000000])
        return data[at:at + 4].hex()

    def test_kinds(self):
        # expected bytes: LLVM's assembler, with the target at 0x90000100 and the word at 0x90000020
        self.assertEqual(self.word(rel.ABS32, b'\xff' * 4, 0x100), '00010090')
        self.assertEqual(self.word(rel.REL32, bytes(4), 0x100), 'e0000000')
        self.assertEqual(self.word(rel.PREL31, bytes(4), 0x10), 'f0ffff7f')
        self.assertEqual(self.word(rel.ABS8, b'\1\2\3\4', 0x1AB), 'ab020304')
        self.assertEqual(self.word(rel.MOVW, bytes.fromhex('000000e3'), 0xABCD), 'cd0b0ae3')
        self.assertEqual(self.word(rel.MOVT, bytes.fromhex('000040e3'), 0xABCD), '000049e3')
        self.assertEqual(self.word(rel.THM_MOVW, bytes.fromhex('40f20000'), 0xABCD), '4af6cd30')
        self.assertEqual(self.word(rel.THM_MOVT, bytes.fromhex('c0f20000'), 0xABCD), 'c9f20000')
        # calls: the list's target already has the 4 or 8 bytes of the processor's lead taken off
        self.assertEqual(self.word(rel.CALL, bytes.fromhex('feffffeb'), 0x100 - 8), '360000eb')
        self.assertEqual(self.word(rel.THM_CALL, bytes.fromhex('fff7feff'), 0x100 - 4), '00f06ef8')
        self.assertEqual(self.word(rel.THM_CALL, bytes.fromhex('fff7feff'), 0x10 - 4), 'fff7f6ff')


if __name__ == '__main__':
    unittest.main()
