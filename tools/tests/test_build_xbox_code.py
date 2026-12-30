# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/build_xbox_code.py (an Xbox / Xbox 360 game's library built on the player's PC
with the build kit; batch 10 of the Xbox cores plan): which recipes it takes, the build kit's
stamp, and --check / --if-changed against a library's stamp. No compiler or game is needed.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import build_xbox_code   # noqa: E402


class RecipeTest(unittest.TestCase):
    def test_external_recipes(self):
        self.assertTrue(build_xbox_code.is_external('freeriders'))    # recipes/x360
        self.assertTrue(build_xbox_code.is_external('sonicriders'))   # recipes/xbox
        self.assertFalse(build_xbox_code.is_external('blackknight'))  # GameCube / Wii
        self.assertFalse(build_xbox_code.is_external('xsawe'))        # an experimental game: no recipe here

    def test_not_an_xbox_recipe(self):
        d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, d)
        status = os.path.join(d, 'status')
        self.assertEqual(build_xbox_code.main(['--game', 'blackknight', '--out', os.path.join(d, 'x.dll'),
                                               '--status', status]), 1)
        with open(status, encoding='utf-8') as f:
            self.assertTrue(f.read().startswith('failed '))


class KitStampTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)

    def part(self, name, text):
        p = os.path.join(self.dir, name)
        with open(p, 'w', encoding='utf-8') as f:
            f.write(text)
        return (name, p)

    def stamp(self, parts):
        dest = os.path.join(self.dir, 'kit')
        s = build_xbox_code.write_kit_stamp(dest, parts)
        with open(os.path.join(dest, 'cores', 'kit_stamp.txt'), encoding='utf-8') as f:
            self.assertEqual(f.read().strip(), s)
        return s

    def test_same_files_same_stamp_in_any_order(self):
        a, b = self.part('a', 'one'), self.part('b', 'two')
        self.assertEqual(self.stamp([a, b]), self.stamp([b, a]))
        self.assertEqual(len(self.stamp([a, b])), 32)

    def test_any_change_changes_it(self):
        a, b = self.part('a', 'one'), self.part('b', 'two')
        first = self.stamp([a, b])
        self.part('b', 'two!')
        self.assertNotEqual(self.stamp([a, b]), first)
        # a file's name counts too (the same bytes under another name)
        self.assertNotEqual(self.stamp([a, ('c', b[1])]), self.stamp([a, b]))


class FreshBuildDirTest(unittest.TestCase):
    """An earlier build folder stays for a quick rebuild unless CMake can't take it any more."""
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.bld = os.path.join(self.dir, 'build')
        self.src = os.path.join(self.dir, 'cores', 'xbox')
        self.cc = os.path.join(self.dir, 'llvm-bin', 'clang-cl.exe')

    def cache(self, compiler, home, cachedir, toolchain=None):
        os.makedirs(self.bld, exist_ok=True)
        with open(os.path.join(self.bld, 'CMakeCache.txt'), 'w', encoding='utf-8') as f:
            f.write(f'CMAKE_C_COMPILER:FILEPATH={compiler.replace(os.sep, "/")}\n'
                    f'CMAKE_HOME_DIRECTORY:INTERNAL={home.replace(os.sep, "/")}\n'
                    f'CMAKE_CACHEFILE_DIR:INTERNAL={cachedir.replace(os.sep, "/")}\n')
            if toolchain:
                f.write(f'CMAKE_TOOLCHAIN_FILE:FILEPATH={toolchain.replace(os.sep, "/")}\n')
        with open(os.path.join(self.bld, 'objects.txt'), 'w') as f:
            f.write('compiled before')

    def test_same_setup_kept(self):
        self.cache(self.cc, self.src, self.bld)
        build_xbox_code.fresh_build_dir(self.bld, self.src, self.cc)
        self.assertTrue(os.path.exists(os.path.join(self.bld, 'objects.txt')))

    def test_other_compiler_or_moved_folder_afresh(self):
        for compiler, home, cachedir in ((os.path.join(self.dir, 'kit', 'clang-cl.exe'), self.src, self.bld),
                                         (self.cc, os.path.join(self.dir, 'old', 'cores', 'xbox'), self.bld),
                                         (self.cc, self.src, os.path.join(self.dir, 'old', 'build'))):
            self.cache(compiler, home, cachedir)
            build_xbox_code.fresh_build_dir(self.bld, self.src, self.cc)
            self.assertFalse(os.path.exists(self.bld))

    def test_no_build_yet(self):
        build_xbox_code.fresh_build_dir(self.bld, self.src, self.cc)   # (nothing to do, no error)
        self.assertFalse(os.path.exists(self.bld))

    def test_changed_toolchain_file_afresh(self):
        # (the MinGW toolchain file's flags are taken only when CMake sets a folder up: an update
        # that changes the file must start the folder afresh, an unchanged one keeps it)
        tc = os.path.join(self.dir, 'llvm-mingw-toolchain.cmake')
        with open(tc, 'w') as f:
            f.write('set(A 1)\n')
        build_xbox_code.fresh_build_dir(self.bld, self.src, self.cc, tc)   # first build: marks it
        self.cache(self.cc, self.src, self.bld, tc)
        build_xbox_code.fresh_build_dir(self.bld, self.src, self.cc, tc)
        self.assertTrue(os.path.exists(os.path.join(self.bld, 'objects.txt')))
        with open(tc, 'w') as f:
            f.write('set(A 2)\n')
        build_xbox_code.fresh_build_dir(self.bld, self.src, self.cc, tc)
        self.assertFalse(os.path.exists(os.path.join(self.bld, 'objects.txt')))
        self.cache(self.cc, self.src, self.bld, tc)
        build_xbox_code.fresh_build_dir(self.bld, self.src, self.cc, tc)   # (marked again: kept)
        self.assertTrue(os.path.exists(os.path.join(self.bld, 'objects.txt')))
        # a folder set up before the mark existed (an earlier version) keeps going and is marked
        os.remove(os.path.join(self.bld, 'recomparch-toolchain.sha256'))
        build_xbox_code.fresh_build_dir(self.bld, self.src, self.cc, tc)
        self.assertTrue(os.path.exists(os.path.join(self.bld, 'objects.txt')))
        self.assertTrue(os.path.exists(os.path.join(self.bld, 'recomparch-toolchain.sha256')))
        # a folder set up without the toolchain file (the Visual Studio build before) starts afresh
        self.cache(self.cc, self.src, self.bld)
        build_xbox_code.fresh_build_dir(self.bld, self.src, self.cc, tc)
        self.assertFalse(os.path.exists(os.path.join(self.bld, 'objects.txt')))


class CheckTest(unittest.TestCase):
    """--check / --if-changed: a library stands while its <library>.stamp equals the kit's."""
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.out = os.path.join(self.dir, 'freeriders.dll')
        self.status = os.path.join(self.dir, 'status')

    def run_check(self, *flags, kit='kit-1'):
        # (no MinGW-w64 sysroot: the Windows build stops at once, as with an incomplete kit)
        with mock.patch.object(build_xbox_code, 'kit_stamp', return_value=kit), \
                mock.patch.object(build_xbox_code, 'find_mingw', return_value=None):
            code = build_xbox_code.main(['--game', 'freeriders', '--out', self.out, '--status', self.status, *flags])
        with open(self.status, encoding='utf-8') as f:
            return code, f.read()

    def write(self, path, text):
        with open(path, 'w', encoding='utf-8') as f:
            f.write(text)

    def test_unchanged_with_the_same_stamp(self):
        self.write(self.out, 'library')
        self.write(self.out + '.stamp', 'kit-1\n')
        self.assertEqual(self.run_check('--check'), (0, "ok unchanged This update doesn't change the game's "
                                                        "code: nothing to build\n"))
        self.assertEqual(self.run_check('--if-changed')[0], 0)

    def test_changed_with_another_stamp_or_none(self):
        self.write(self.out, 'library')
        self.write(self.out + '.stamp', 'kit-0\n')
        code, status = self.run_check('--check')
        self.assertEqual(code, 0)
        self.assertTrue(status.startswith('ok changed '))
        os.remove(self.out + '.stamp')
        self.assertTrue(self.run_check('--check')[1].startswith('ok changed '))

    def test_if_changed_builds_and_says_why_it_cant(self):
        # another stamp: --if-changed goes on to build, which without the kit's MinGW-w64 sysroot
        # stops with the message the hub shows (the status line); nothing asks for Visual Studio
        self.write(self.out, 'library')
        self.write(self.out + '.stamp', 'kit-0\n')
        code, status = self.run_check('--if-changed')
        self.assertEqual(code, 1)
        if os.name == 'nt':
            self.assertIn('MinGW-w64 sysroot', status)
            self.assertNotIn('Visual Studio', status)
        self.assertTrue(status.startswith('failed '))


class OutputFolderTest(unittest.TestCase):
    """Where CMake's project puts the library: beside the build folder as always (another place would
    build every player's game again), inside it only below a folder with a "%" in its name."""
    def test_place(self):
        work = os.path.join('games', 'Sonic', 'build')
        self.assertEqual(build_xbox_code.output_folder(work, 'xbox'), os.path.join(work, 'xbox-out'))
        self.assertEqual(build_xbox_code.output_folder(work, 'x360'), os.path.join(work, 'x360-out'))
        work = os.path.join('100% games', 'Sonic', 'build')
        for console in ('xbox', 'x360'):
            self.assertEqual(os.path.dirname(build_xbox_code.output_folder(work, console)),
                             os.path.join(work, f'{console}-build'))

    def build(self, work, game):
        """A whole run of the script for Windows (on any computer) with stand-ins for the tools: "CMake"
        notes the folder the configure command gives it for the library and "compiles" one into it, as
        cores/<console>/game.cmake does. Returns the build folder and that folder."""
        recipe, _ = build_xbox_code.find_recipe(game)
        console = 'x360' if recipe['core'] == 'core_x360' else 'xbox'
        install, out = os.path.join(work, '..', 'game'), os.path.join(work, '..', 'game_code', 'lib.dll')
        release = os.path.join(install, recipe['releases'][0]['id'])
        os.makedirs(release)
        with open(os.path.join(release, 'default.xex' if console == 'x360' else 'default.xbe'), 'w') as f:
            f.write('made up')
        told = {}

        def run(_, cmd, env, text, cwd=None):
            if '-B' in cmd:
                told['build'] = cmd[cmd.index('-B') + 1]
                told['out'] = next(c.split('=', 1)[1] for c in cmd if c.startswith(f'-DRECOMP_{console.upper()}_OUT_DIR='))
                os.makedirs(told['build'], exist_ok=True)
            elif '--out-root' in cmd:   # (cores/xbox/generate.py)
                os.makedirs(os.path.join(cmd[cmd.index('--out-root') + 1], game))
            elif '--build' in cmd:
                made = os.path.join(told['out'], recipe['app_name'])
                os.makedirs(made)
                with open(os.path.join(made, f'recomparch_{console}.dll'), 'w') as f:
                    f.write('library of ' + game)
            return True

        fake = os.path.join(work, 'no tools')
        with mock.patch.multiple(build_xbox_code, WINDOWS=True, find_windows_tool=lambda n: n, find_mingw=lambda: fake,
                                 find_llvm=lambda: fake, find_rexglue_sdk=lambda: fake, find_xboxrecomp=lambda: fake,
                                 compiler_names=lambda llvm, w: (fake, [], [])), \
                mock.patch.object(build_xbox_code.Build, 'run', run), mock.patch('xbox_code_inputs.Inputs'):
            self.assertEqual(build_xbox_code.main(['--game', game, '--out', out, '--work', work, '--install', install,
                                                   '--status', os.path.join(work, 'status'),
                                                   '--progress', os.path.join(work, 'progress')]), 0)
        with open(out) as f:
            self.assertEqual(f.read(), 'library of ' + game)
        return os.path.normpath(told['build']), os.path.normpath(told['out'])

    def test_used_by_the_build(self):
        # the folder CMake is told, and the one the finished library is then taken from: both places
        with tempfile.TemporaryDirectory() as d:
            for game, console in (('sonicriders', 'xbox'), ('freeriders', 'x360')):
                for name in ('plain', '100% games'):
                    with self.subTest(game=game, folder=name):
                        work = os.path.join(d, name, game, 'build')
                        os.makedirs(work)
                        bld, out = self.build(work, game)
                        self.assertEqual(bld, os.path.join(work, f'{console}-build'))
                        self.assertEqual(out, os.path.join(bld, 'out') if '%' in name else os.path.join(work, f'{console}-out'))


class InstallLibraryTest(unittest.TestCase):
    """The finished library is MOVED into game_code/ (no second copy in <work>/<console>-out/), as a
    GameCube/Wii build keeps its library only there (DESIGN.md "Build files like GC/Wii")."""
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.built = os.path.join(self.dir, 'work', 'x360-out', 'FreeRiders', 'recomparch_x360.dll')
        self.out = os.path.join(self.dir, 'game_code', 'freeriders.dll')
        os.makedirs(os.path.dirname(self.built))

    def write(self, path, text):
        with open(path, 'w', encoding='utf-8') as f:
            f.write(text)

    def read(self, path):
        with open(path, encoding='utf-8') as f:
            return f.read()

    def test_moved_not_copied(self):
        self.write(self.built, 'new library')
        build_xbox_code.install_library(self.built, self.out)   # (game_code/ made as needed)
        self.assertEqual(self.read(self.out), 'new library')
        self.assertFalse(os.path.exists(self.built))
        self.assertFalse(os.path.exists(self.out + '.new'))

    def test_replaces_the_old_library(self):
        os.makedirs(os.path.dirname(self.out))
        self.write(self.out, 'old library')
        self.write(self.built, 'new library')
        build_xbox_code.install_library(self.built, self.out)
        self.assertEqual(self.read(self.out), 'new library')
        self.assertEqual(os.listdir(os.path.dirname(self.out)), ['freeriders.dll'])

    def test_another_drive_copies_then_removes(self):
        # (os.replace refuses across drives: copied, then the build's file removed)
        self.write(self.built, 'new library')
        real = os.replace
        calls = []

        def replace(src, dst):
            calls.append(src)
            if src == self.built:
                raise OSError(18, 'Invalid cross-device link')
            return real(src, dst)
        with mock.patch.object(build_xbox_code.os, 'replace', side_effect=replace):
            build_xbox_code.install_library(self.built, self.out)
        self.assertEqual(calls[0], self.built)
        self.assertEqual(self.read(self.out), 'new library')
        self.assertFalse(os.path.exists(self.built))


class GenerationSkipTest(unittest.TestCase):
    """The original Xbox's reading step is skipped when it finished before from the same inputs
    (as GameCube/Wii's analysis reruns only when its inputs changed)."""
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        d = self.dir
        self.xbe = os.path.join(d, 'game', 'SR', 'default.xbe')
        self.recipe = os.path.join(d, 'recipe')
        self.toolkit = os.path.join(d, 'toolkit')
        self.gen_py = os.path.join(d, 'generate.py')
        for p, text in ((self.xbe, 'xbe'), (os.path.join(self.recipe, 'recipe.json'), '{}'),
                        (os.path.join(self.toolkit, 'tools', 'recomp', 'translator.py'), 'v1'), (self.gen_py, 'g')):
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, 'w', encoding='utf-8') as f:
                f.write(text)
        self.mark = os.path.join(d, 'xbox-gen', 'sr', build_xbox_code.GENERATED)
        os.makedirs(os.path.join(os.path.dirname(self.mark), 'gen'))

    def inputs(self):
        return build_xbox_code.generation_inputs(self.xbe, self.recipe, self.toolkit, self.gen_py)

    def finished(self):
        with open(self.mark, 'w', encoding='utf-8') as f:
            f.write(self.inputs() + '\n')
        with open(os.path.join(os.path.dirname(self.mark), 'gen', 'sr_recomp_0000.c'), 'w') as f:
            f.write('/* c */')

    def test_same_inputs_skip(self):
        self.assertFalse(build_xbox_code.generated_already(self.mark, self.inputs()))   # (never ran)
        self.finished()
        self.assertTrue(build_xbox_code.generated_already(self.mark, self.inputs()))

    def test_any_input_change_reads_again(self):
        self.finished()
        for p, text in ((os.path.join(self.toolkit, 'tools', 'recomp', 'translator.py'), 'v2'),
                        (os.path.join(os.path.dirname(self.xbe), 'icall_targets.dump'), 'calls'),
                        (os.path.join(self.recipe, 'icall_sites.json'), '[]')):
            with open(p, 'w', encoding='utf-8') as f:
                f.write(text)
            self.assertFalse(build_xbox_code.generated_already(self.mark, self.inputs()), p)
            self.finished()

    def test_unread_files_dropped_after_reading(self):
        out = os.path.dirname(self.mark)
        keep = [os.path.join(out, 'gen', 'sr_recomp_0000.c'), os.path.join(out, 'icall_targets.json'),
                os.path.join(out, 'pipeline', 'disasm', 'functions.json')]
        drop = [os.path.join(out, 'pipeline', 'disasm', 'asm', 'text.asm'), os.path.join(out, 'default.xbe')]
        for p in keep + drop:
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, 'w', encoding='utf-8') as f:
                f.write('x')
        build_xbox_code.drop_unread(out)
        self.assertEqual([os.path.exists(p) for p in keep], [True] * len(keep))
        self.assertEqual([os.path.exists(p) for p in drop], [False] * len(drop))
        self.assertTrue(os.path.exists(self.xbe))   # (the installed one is never touched)

    def test_no_c_files_reads_again(self):
        self.finished()
        os.remove(os.path.join(os.path.dirname(self.mark), 'gen', 'sr_recomp_0000.c'))
        self.assertFalse(build_xbox_code.generated_already(self.mark, self.inputs()))


class GenerateKeepsGenTest(unittest.TestCase):
    """cores/xbox/generate.py writes gen/ over in place: it no longer empties it first, so the
    recompiler's write_if_changed leaves unchanged chunks with their old time and Ninja compiles
    only what changed (a stopped original Xbox build goes on, as a GameCube/Wii one does)."""
    def test_gen_is_not_emptied(self):
        with open(os.path.join(build_xbox_code.ROOT, 'cores', 'xbox', 'generate.py'), encoding='utf-8') as f:
            code = f.read()
        self.assertNotIn('os.remove(os.path.join(gen', code)
        self.assertIn('write_if_changed', code)


@unittest.skipUnless(sys.platform.startswith('linux'), 'the Linux build: the system C++ library, CMake and Ninja')
class LinuxTest(unittest.TestCase):
    """Xbox 360 games build on Linux with the kit plus the system's tools, and so do the original Xbox's."""
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.status = os.path.join(self.dir, 'status')

    def run_build(self, game, *, tools=True):
        with mock.patch.object(build_xbox_code, 'kit_stamp', return_value='kit-1'), \
                mock.patch.object(build_xbox_code, 'find_llvm', return_value=self.dir), \
                mock.patch.object(build_xbox_code.shutil, 'which', return_value='/usr/bin/x' if tools else None), \
                mock.patch.object(build_xbox_code, 'find_cxx_headers', return_value='/usr/include/c++/14' if tools else None):
            code = build_xbox_code.main(['--game', game, '--out', os.path.join(self.dir, 'x.so'), '--status', self.status,
                                         '--install', self.dir, '--work', os.path.join(self.dir, 'work')])
        with open(self.status, encoding='utf-8') as f:
            return code, f.read()

    def test_original_xbox_goes_past_the_tool_check(self):
        code, status = self.run_build('sonicriders')
        self.assertEqual(code, 1)   # (no installed game in this test)
        self.assertNotIn('Linux yet', status)
        self.assertNotIn('missing:', status)

    def test_missing_tools_are_named(self):
        for game in ('freeriders', 'sonicriders'):
            code, status = self.run_build(game, tools=False)
            self.assertEqual(code, 1)
            self.assertIn('apt install g++ cmake ninja-build', status)
            self.assertIn('missing: cmake, ninja, C++ library', status)


if __name__ == '__main__':
    unittest.main()
