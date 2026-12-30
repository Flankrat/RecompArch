# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/build_rom_code.py with made-up Game Boy, PlayStation and DS programs: the library it builds, the stamp in it,
what a second build compiles, and the note of missing code. Needs clang and lld (skipped without).

  python -m unittest discover -s tools/tests -v
"""
import contextlib
import ctypes
import importlib.util
import io
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from unittest import mock

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
sys.path.insert(0, TOOLS)
import build_game_dll  # noqa: E402
import build_rom_code  # noqa: E402
import stage_build_kit  # noqa: E402
from ps1 import exe  # noqa: E402


def program():
    """nop; jp 0150; at 0150: ld hl,0200; jp hl (what is at 0200 can't be seen from here)"""
    rom = bytearray(0x8000)
    rom[0x100:0x104] = bytes([0x00, 0xC3, 0x50, 0x01])
    rom[0x150:0x154] = bytes([0x21, 0x00, 0x02, 0xE9])
    rom[0x200:0x203] = bytes([0x3C, 0x18, 0xFD])   # inc a; jr 0200
    return bytes(rom)


def playstation_program():
    """addiu $2, $0, 5; jal 80010014; nop; loop: j loop; nop; at 80010014: jr $31; addiu $2, $2, 1"""
    words = [0x24020005, 0x0C004005, 0, 0x08004003, 0, 0x03E00008, 0x24420001]
    return exe.build(0x80010000, 0x80010000, struct.pack(f'<{len(words)}I', *words))


class Piece(ctypes.Structure):   # (runtime/mips/mips_state.h MipsPiece, as far as it is read here)
    _fields_ = [('name', ctypes.c_char_p), *[(n, ctypes.c_void_p) for n in ('base', 'funcs', 'ranges', 'sorted')],
                ('entries', ctypes.POINTER(ctypes.c_uint32 * 2)), ('func_count', ctypes.c_uint32), ('range_count', ctypes.c_uint32),
                ('entry_count', ctypes.c_uint32)]


class Library(ctypes.Structure):   # (runtime/ps1/ps1_play.h Ps1Library)
    _fields_ = [('abi', ctypes.c_uint32), ('count', ctypes.c_uint32), ('pieces', ctypes.POINTER(ctypes.POINTER(Piece)))]


def have_tools():
    try:
        llvm = build_game_dll.find_llvm(None)
    except SystemExit:
        return False
    linker = {'windows': 'lld-link', 'macos': 'ld64.lld'}.get(build_game_dll.host_target(), 'ld.lld')
    return all(os.path.exists(build_game_dll.tool(llvm, t)[1]) for t in ('clang', linker))


class StampTest(unittest.TestCase):
    def test_every_console_can_be_used(self):
        # (on a player's PC a broken one stops only itself; here it must be seen)
        self.assertEqual(build_rom_code.BROKEN, {})
        with mock.patch.dict(build_rom_code.BROKEN, {'core_x': 'core_x.py: ImportError: no y'}):
            for f in (build_rom_code.stamps_cpp, build_rom_code.kit_files):
                self.assertRaisesRegex(RuntimeError, 'no y', f)

    def test_every_file_is_there_and_in_the_build_kit(self):
        root = os.path.join(TOOLS, '..')
        kit = stage_build_kit.kit_files()
        for rel in build_rom_code.kit_files():
            self.assertTrue(os.path.exists(os.path.join(root, *rel.split('/'))), rel)
            self.assertIn(rel, kit)
        self.assertEqual(len(kit), len(set(kit)))

    def test_the_table_holds_every_core(self):
        text = build_rom_code.stamps_cpp()
        for core in build_rom_code.CORES:
            self.assertIn(f'{{ "{core}", "{build_rom_code.stamp(core)}" }}', text)

    def test_a_console_with_a_file_of_its_own(self):
        with tempfile.TemporaryDirectory() as folder:
            shutil.copy(os.path.join(TOOLS, 'library_console_test', 'core_madeup.py'), folder)
            for name in ('core_x.py.bak', 'notes.py', 'core_.py'):
                with open(os.path.join(folder, name), 'w') as f:
                    f.write('raise SystemExit("not a console")')
            found = build_rom_code.library_cores(folder)
        self.assertEqual(list(found), ['core_madeup'])
        self.assertEqual(found['core_madeup']['files'][0], 'tools/library_cores/core_madeup.py')
        self.assertEqual(build_rom_code.library_cores(os.path.join(TOOLS, 'no such folder')), {})


def link_folder(link, to):
    """A folder that is somewhere else: a junction on Windows (which needs no rights), a symbolic link elsewhere"""
    if os.name == 'nt':
        import _winapi
        _winapi.CreateJunction(to, link)
    else:
        os.symlink(to, link, target_is_directory=True)


class KeepOnlyTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name
        self.note = self.put('work/version.txt', 'one')

    def put(self, name, text=''):
        path = os.path.join(self.dir, *name.split('/'))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'w') as f:
            f.write(text)
        return path

    def keep(self, now):
        build_rom_code.keep_only(self.note, now, *(os.path.join(self.dir, 'work', n) for n in build_rom_code.OBJECTS))
        with open(self.note) as f:
            self.assertEqual(f.read(), now)

    def test_only_its_own_files(self):
        gone = [self.put(f'work/{n}') for n in ('objs/a.c.o', 'objs/a.c.o.d', 'objects/b.cpp.o')]
        stay = [self.put(n) for n in ('work/objs/flags.sha1', 'work/objs/a.c', 'work/generated/c.o', 'elsewhere/d.o', 'elsewhere/deep/e.o.d')]
        link_folder(os.path.join(self.dir, 'work', 'objs', 'link'), os.path.join(self.dir, 'elsewhere'))
        link_folder(os.path.join(self.dir, 'work', 'link'), os.path.join(self.dir, 'elsewhere'))
        self.keep('one')
        self.assertTrue(all(map(os.path.exists, gone + stay)))
        self.keep('two')
        self.assertEqual([p for p in gone if os.path.exists(p)], [])
        self.assertEqual([p for p in stay if not os.path.exists(p)], [])

    def test_a_folder_of_objects_that_is_somewhere_else(self):
        # (a player with a full disk put it on another one: the build's objects are there)
        for name in build_rom_code.OBJECTS:
            with self.subTest(name):
                obj = self.put(f'{name} on another disk/a.c.o')
                link_folder(os.path.join(self.dir, 'work', name), os.path.dirname(obj))
                self.keep(f'for {name}')
                self.assertFalse(os.path.exists(obj))

    def test_two_builds_at_once(self):
        objects, real = [self.put(f'work/objs/{n}.o') for n in 'abc'], os.remove

        def remove(path):   # the other one is always a little faster
            real(path)
            real(path)
        with mock.patch.object(os, 'remove', remove):
            self.keep('two')
        self.assertEqual([p for p in objects if os.path.exists(p)], [])


@unittest.skipUnless(have_tools(), 'no clang and lld here')
class BuildTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name
        self.rom = os.path.join(self.dir, 'rom.bin')
        with open(self.rom, 'wb') as f:
            f.write(program())

    def build(self, n, core='core_gb'):
        # (a library of its own each time: a loaded one stays loaded)
        out = os.path.join(self.dir, f'game{n}' + ('.dll' if os.name == 'nt' else '.so'))
        status = os.path.join(self.dir, 'status')
        r = subprocess.run([sys.executable, os.path.join(TOOLS, 'build_rom_code.py'), '--core', core, '--rom', self.rom,
                            '--out', out, '--work', os.path.join(self.dir, 'build'), '--status', status,
                            '--missed', os.path.join(self.dir, 'missed_code.txt')], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        with open(status, encoding='utf-8') as f:
            self.assertTrue(f.read().startswith('ok '))
        return out, r.stdout

    @staticmethod
    def functions(out):
        lib = ctypes.CDLL(out)
        lib.recomp_gb_game.restype = ctypes.POINTER(ctypes.c_uint32 * 4)
        return list(lib.recomp_gb_game().contents)

    def test_build_again_and_with_missing_code(self):
        out, log = self.build(1)
        self.assertIn('compiling 3 of 3 files', log)
        abi, size, _, count = self.functions(out)
        self.assertEqual((abi, size), (2, 0x8000))
        with open(out, 'rb') as f:
            self.assertIn(build_rom_code.stamp('core_gb').encode(), f.read())
        _, log = self.build(2)
        self.assertIn('compiling 0 of 3 files', log)
        # what the game ran at 0200 was noted: now it is compiled too
        with open(os.path.join(self.dir, 'missed_code.txt'), 'w') as f:
            f.write('sm83 rom 200 0\n')
        out, log = self.build(3)
        self.assertNotIn('compiling 0', log)
        self.assertGreater(self.functions(out)[3], count)

    def test_what_another_version_compiled_goes(self):
        # (an update whose files are older than the objects: test_build_kit.py)
        self.build(1)
        objs, note = os.path.join(self.dir, 'build', 'objs'), os.path.join(self.dir, 'build', 'version.txt')
        with open(note, encoding='utf-8') as f:
            self.assertEqual(f.read(), build_rom_code.stamp('core_gb'))
        for n, text in enumerate(('rom:core_gb:0123456789abcdef', None, '\udcff'), 2):   # another version's, one before there was a note, a damaged one
            os.remove(note)
            if text:
                with open(note, 'w', encoding='utf-8', errors='surrogateescape') as f:
                    f.write(text)
            self.assertIn('compiling 3 of 3 files', self.build(n)[1])
            self.assertIn('compiling 0 of 3 files', self.build(n)[1])
        # other options for the compiler: the same
        with open(os.path.join(objs, 'flags.sha1'), 'w') as f:
            f.write('others')
        self.assertIn('compiling 3 of 3 files', self.build(5)[1])

    def test_its_objects_on_another_disk(self):
        other, work = os.path.join(self.dir, 'another disk'), os.path.join(self.dir, 'build')
        os.makedirs(other)
        os.makedirs(work)
        link_folder(os.path.join(work, 'objs'), other)
        self.assertIn('compiling 3 of 3 files', self.build(1)[1])
        self.assertIn('compiling 0 of 3 files', self.build(2)[1])
        with open(os.path.join(work, 'version.txt'), 'w') as f:
            f.write('rom:core_gb:0123456789abcdef')
        self.assertIn('compiling 3 of 3 files', self.build(3)[1])

    def test_a_build_that_was_stopped_goes_on(self):
        # Its very first build too. (Stopped: one file is compiled, the next one never begins)
        import build_game_dll as dll
        real, begun = subprocess.run, []

        def run(command, *args, **more):
            if '-c' in command:
                begun.append(command[command.index('-c') + 1])
                if len(begun) > 1:
                    raise KeyboardInterrupt
            return real(command, *args, **more)
        out, work = os.path.join(self.dir, 'stopped' + ('.dll' if os.name == 'nt' else '.so')), os.path.join(self.dir, 'build')
        with mock.patch.object(sys, 'argv', ['x', '--core', 'core_gb', '--rom', self.rom, '--out', out, '--work', work, '--jobs', '1']), \
                mock.patch.object(dll.subprocess, 'run', run), contextlib.redirect_stdout(io.StringIO()):
            self.assertRaises(KeyboardInterrupt, build_rom_code.main)
        self.assertFalse(os.path.exists(out))
        self.assertIn('compiling 2 of 3 files', self.build(1)[1])

    def test_a_header_missing_in_the_list_is_noticed(self):
        # (the build kit holds only what the list names: a player's build would not find it)
        files = build_rom_code.CORES['core_gb']['files']
        short = tuple(f for f in files if f != 'runtime/retro/retro_abi.h')
        self.assertNotEqual(short, files)
        out = os.path.join(self.dir, 'short.dll')
        with mock.patch.dict(build_rom_code.CORES['core_gb'], files=short), contextlib.redirect_stdout(io.StringIO()) as said, \
                mock.patch.object(sys, 'argv', ['build_rom_code.py', '--core', 'core_gb', '--rom', self.rom, '--out', out]):
            self.assertEqual(build_rom_code.main(), 1)
        self.assertIn("CORES['core_gb'] lacks runtime/retro/retro_abi.h", said.getvalue())
        self.assertFalse(os.path.exists(out))
        # a player's build, from a kit that has the header through another console, goes on
        import code_stamp
        with mock.patch.dict(build_rom_code.CORES['core_gb'], files=short), contextlib.redirect_stdout(io.StringIO()) as said, \
                mock.patch.object(code_stamp, 'kit_files', return_value={'runtime/retro/retro_abi.h'}), \
                mock.patch.object(sys, 'argv', ['build_rom_code.py', '--core', 'core_gb', '--rom', self.rom, '--out', out]):
            self.assertFalse(build_rom_code.main(), said.getvalue())
        self.assertTrue(os.path.exists(out))

    def build_nes(self, rom, n):
        with open(self.rom, 'wb') as f:
            f.write(rom)
        out = os.path.join(self.dir, f'nes{n}' + ('.dll' if os.name == 'nt' else '.so'))
        r = subprocess.run([sys.executable, os.path.join(TOOLS, 'build_rom_code.py'), '--core', 'core_nes', '--rom', self.rom,
                            '--out', out, '--work', os.path.join(self.dir, 'nes'),
                            '--missed', os.path.join(self.dir, 'missed_code.txt')], capture_output=True, text=True)
        return out, r

    def test_an_nes_library(self):
        sys.path.insert(0, os.path.join(TOOLS, 'nes_test'))
        import make_machine

        class Game(ctypes.Structure):
            _fields_ = [(n, ctypes.c_uint32) for n in ('abi', 'size', 'crc', 'count')] + [('blocks', ctypes.c_void_p)]

        def ask(out, abi):
            get = ctypes.CDLL(out).recomp_nes_game
            get.restype = ctypes.POINTER(Game)
            found = get(ctypes.c_uint32(abi))
            return found.contents if found else None
        rom = make_machine.game()
        out, r = self.build_nes(rom, 1)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        game = ask(out, 1)
        self.assertEqual((game.abi, game.size, game.crc), (1, len(rom), zlib.crc32(rom)))
        self.assertGreater(game.count, 10)
        self.assertIsNone(ask(out, 2))   # another version's program gets nothing
        # the two banks at 8000 are only known from a session's list; lines nobody can read are left out
        with open(os.path.join(self.dir, 'missed_code.txt'), 'w') as f:
            f.write('nes rom 0 20\nnes rom 2000 20\nnes rom x 20\nnes rom 0\nsm83 rom 0 20\nnes rom 0 40\nnes rom fffffff 3f\n')
        out, r = self.build_nes(rom, 2)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(ask(out, 1).count, game.count + 2)
        # a board nobody knows still gives a library; a file that isn't one says so
        out, r = self.build_nes(b'NES\x1a' + bytes([2, 0, 0xF0, 0xF0]) + bytes(8) + rom[16:], 3)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        out, r = self.build_nes(rom[:5000], 4)
        self.assertEqual(r.returncode, 1)
        self.assertIn('cut off', r.stdout)
    def test_a_playstation_program(self):
        with open(self.rom, 'wb') as f:
            f.write(playstation_program())
        out, log = self.build(1, 'core_ps1')
        self.assertIn('2 functions', log)
        lib = ctypes.CDLL(out)
        lib.recomp_ps1_game.restype = ctypes.POINTER(Library)
        lib.recomp_ps1_game.argtypes = [ctypes.c_uint32]
        library = lib.recomp_ps1_game(1).contents
        self.assertEqual((library.abi, library.count), (2, 1))
        piece = library.pieces[0].contents
        self.assertEqual((piece.name, piece.func_count), (b'main', 2))
        entries = {piece.entries[i][0] & 0x1FFFFFFF for i in range(piece.entry_count)}
        self.assertLessEqual({0x10000, 0x1000C, 0x10014}, entries)   # the start, where the call comes back to, the function
        with open(out, 'rb') as f:
            self.assertIn(build_rom_code.stamp('core_ps1').encode(), f.read())
        self.assertIn('compiling 0 of', self.build(2, 'core_ps1')[1])

    @unittest.skipUnless(build_game_dll.host_target() in build_rom_code.CORES['core_nds']['targets'], "the DS's code can't be built for this system yet")
    def test_a_ds_program(self):
        # (one of recomparch_nds_test's own programs: C++ built without any C++ library, melonDS's objects through
        # runtime/nds/library/nds_view.h; what it does with a console is that test's part "game library")
        sys.path.insert(0, os.path.join(TOOLS, 'nds_test'))
        import make_code
        import make_programs
        words = make_code.OWN_CODE['smc_call']
        with open(self.rom, 'wb') as f:
            f.write(make_programs.rom('smc_call', struct.pack(f'<{len(words)}I', *words), struct.pack('<I', make_code.LOOP)))
        out, log = self.build(1, 'core_nds')
        self.assertIn('functions', log)
        entry = ctypes.CDLL(out).recomp_nds_game
        entry.restype, entry.argtypes = ctypes.c_void_p, [ctypes.c_uint32, ctypes.c_uint64, ctypes.c_void_p]
        self.assertIsNone(entry(1, 0, None))   # (another layout and no table: refused before anything is used)
        with open(out, 'rb') as f:
            self.assertIn(build_rom_code.stamp('core_nds').encode(), f.read())
        self.assertIn('compiling 0 of', self.build(2, 'core_nds')[1])

    def test_a_damaged_playstation_program_is_said(self):
        whole = playstation_program()
        for damaged in (whole[:-1], whole[:0x7FF], b'PS-X EXF' + whole[8:]):
            with open(self.rom, 'wb') as f:
                f.write(damaged)
            status = os.path.join(self.dir, 'status')
            r = subprocess.run([sys.executable, os.path.join(TOOLS, 'build_rom_code.py'), '--core', 'core_ps1', '--rom', self.rom,
                                '--out', os.path.join(self.dir, 'g.dll'), '--status', status], capture_output=True, text=True)
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
            self.assertNotIn('Traceback', r.stderr)
            with open(status, encoding='utf-8') as f:
                self.assertRegex(f.read(), 'failed This .*PlayStation program')

    def made_up(self, rom, n, **changes):
        """build_rom_code's own main() with the made-up console's entry, changed"""
        spec = importlib.util.spec_from_file_location('core_madeup', os.path.join(TOOLS, 'library_console_test', 'core_madeup.py'))
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        with open(self.rom, 'wb') as f:
            f.write(rom)
        out, status = os.path.join(self.dir, f'own{n}' + ('.dll' if os.name == 'nt' else '.so')), os.path.join(self.dir, 'status')
        with mock.patch.dict(build_rom_code.CORES, {'core_madeup': {**module.CORE, **changes}}), \
                mock.patch.object(sys, 'argv', ['x', '--core', 'core_madeup', '--rom', self.rom, '--out', out, '--status', status,
                                                '--work', os.path.join(self.dir, 'own')]), contextlib.redirect_stdout(io.StringIO()) as said:
            code = build_rom_code.main()
            stamp = build_rom_code.stamp('core_madeup')
        with open(status, encoding='utf-8') as f:
            return code, out, f.read(), said.getvalue(), stamp

    def test_a_console_whose_code_is_cxx(self):
        class Game(ctypes.Structure):
            _fields_ = [('abi', ctypes.c_uint32), ('seed', ctypes.c_uint32), ('step', ctypes.CFUNCTYPE(ctypes.c_uint32, ctypes.c_uint32))]
        rom = b'MADE-UP\0' + struct.pack('<I', 77)
        code, out, status, said, stamp = self.made_up(rom, 1)
        self.assertEqual((code, status[:3]), (0, 'ok '), said)
        get = ctypes.CDLL(out).recomp_madeup_game
        get.restype = ctypes.POINTER(Game)
        game = get().contents
        self.assertEqual((game.abi, game.seed, game.step(3)), (1, 77, 3 * 1664525 + 77))
        with open(out, 'rb') as f:
            self.assertIn(stamp.encode(), f.read())
        self.assertIn('compiling 0 of 2', self.made_up(rom, 2)[3])
        code, _, status, _, _ = self.made_up(b'something else', 3)
        self.assertEqual((code, status), (1, "failed This isn't a made-up game\n"))

    def test_a_console_that_builds_by_itself(self):
        jobs = []

        def build(job):
            jobs.append(job)
            job.progress(2, 1, 1, 'Compiling')
            with open(job.out, 'w') as f:
                f.write(job.stamp)
        code, out, status, said, stamp = self.made_up(b'x', 4, build=build)
        self.assertEqual((code, status[:3]), (0, 'ok '), said)
        self.assertEqual((jobs[0].rom, jobs[0].out, jobs[0].missed, jobs[0].stamp), (os.path.abspath(self.rom), os.path.abspath(out), None, stamp))
        self.assertTrue(os.path.isdir(jobs[0].work) and os.path.isdir(jobs[0].llvm))
        self.assertEqual(self.made_up(b'x', 5, build=lambda job: 'this game needs more memory')[2], 'failed this game needs more memory\n')
        # what it compiled is there the next time, but not in another version (whose files' names are this one's here)
        obj, other = (os.path.join(jobs[0].work, 'objects', n) for n in ('a.cpp.o', 'a.cpp'))
        os.makedirs(os.path.dirname(obj))
        for path in (obj, other):
            open(path, 'w').close()
        there = []
        for files in ((), (), ('tools/build_game_dll.py',)):
            self.made_up(b'x', 5, build=lambda job: there.append((os.path.exists(obj), os.path.exists(other))), files=files or ('tools/library_console_test/madeup_game.h',))
        self.assertEqual(there, [(True, True), (True, True), (False, True)])
        # it says nothing, and there is no library, or only one from an older version
        self.assertIn('was not built', self.made_up(b'x', 6, build=lambda job: None)[2])
        with open(out, 'w') as f:
            f.write('rom:core_madeup:0123456789abcdef')
        self.assertIn('was not built', self.made_up(b'x', 4, build=lambda job: None)[2])

    def test_a_broken_console_stops_only_itself(self):
        # a build kit as on a player's PC, with consoles whose own files are damaged in it or missing
        kit = os.path.join(self.dir, 'kit')
        scripts = [f'tools/{n}' for n in os.listdir(TOOLS) if n.endswith('.py')]
        for rel in {*scripts, *build_rom_code.kit_files()}:
            os.makedirs(os.path.dirname(os.path.join(kit, *rel.split('/'))), exist_ok=True)
            shutil.copy(os.path.join(TOOLS, '..', *rel.split('/')), os.path.join(kit, *rel.split('/')))
        cores = os.path.join(kit, 'tools', 'library_cores')
        os.makedirs(cores, exist_ok=True)
        entry = "CORE = {'recompile': recompile, 'header': 'x.h', 'export': '', 'declare': '', 'files': ()}\n"
        broken = {'core_module': ('from no_such_recompiler import CORE\n', 'no_such_recompiler'),
                  'core_error': ("raise ValueError('its table is damaged')\n", 'its table is damaged'),
                  'core_exit': ("raise SystemExit('it gave up')\n", 'it gave up'),
                  'core_syntax': ('CORE = {\n', 'core_syntax.py'),
                  'core_empty': ('', 'CORE'),
                  'core_nolist': ("CORE = {'header': 'x.h'}\n", 'files'),
                  'core_later': ('def recompile(rom, out_dir, missed):\n    import no_such_part\n' + entry, 'no_such_part')}
        for core, (text, _) in broken.items():
            with open(os.path.join(cores, core + '.py'), 'w') as f:
                f.write(text)
        shutil.copy(os.path.join(TOOLS, 'library_console_test', 'core_madeup.py'), cores)
        broken['core_madeup'] = (None, 'tools/library_console_test/madeup_game.h is missing')
        broken['core_gone'] = (None, 'tools/library_cores/core_gone.py is missing')

        def run(*args):
            return subprocess.run([sys.executable, os.path.join(kit, 'tools', 'build_rom_code.py'), *args], capture_output=True, text=True)
        out, status = os.path.join(self.dir, 'kit_game' + ('.dll' if os.name == 'nt' else '.so')), os.path.join(self.dir, 'status')
        llvm = build_game_dll.find_llvm(None)
        r = run('--core', 'core_gb', '--rom', self.rom, '--out', out, '--status', status, '--llvm', llvm)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertTrue(build_rom_code.holds_stamp(out, 'core_gb'))
        for core, (_, why) in broken.items():
            with self.subTest(core=core):
                r = run('--core', core, '--rom', self.rom, '--out', out + 'x', '--status', status, '--llvm', llvm)
                self.assertEqual((r.returncode, r.stderr), (1, ''), r.stdout)
                with open(status, encoding='utf-8') as f:
                    said = f.read()
                self.assertTrue(said.startswith("failed the part of RecompArch that builds this console's games can't be used. "), said)
                self.assertIn(why, said)
                self.assertEqual(said.count('\n'), 1, said)
                self.assertFalse(os.path.exists(out + 'x'))
        # the program's own build, in a checkout, stops there
        self.assertNotEqual(run('--stamps-cpp', out + '.cpp').returncode, 0)
        self.assertFalse(os.path.exists(out + '.cpp'))

    def test_a_file_that_is_not_there_is_said(self):
        status = os.path.join(self.dir, 'status')
        r = subprocess.run([sys.executable, os.path.join(TOOLS, 'build_rom_code.py'), '--core', 'core_gb', '--rom',
                            self.rom + 'x', '--out', os.path.join(self.dir, 'g.dll'), '--status', status],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 1)
        with open(status, encoding='utf-8') as f:
            self.assertTrue(f.read().startswith('failed '))


if __name__ == '__main__':
    unittest.main()
