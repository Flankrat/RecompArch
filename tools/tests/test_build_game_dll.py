# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/build_game_dll.py: the source list and the incremental check (clang dependency files)."""
import contextlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..'))
import build_game_dll as b  # noqa: E402


class BuildGameDllTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, name, text=''):
        p = os.path.join(self.dir, name)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, 'w') as f:
            f.write(text)
        return p

    def test_sources_keep_order_and_subfolders(self):
        # sources.txt lists the heaviest first: that order is kept (blank lines ignored)
        self.write('sources.txt', 'ppc_regions.cpp\nppc_recomp.9.cpp\n\nrsbe01/ppc_func_mapping.cpp\n')
        self.assertEqual(b.sources(self.dir), [os.path.join(self.dir, 'ppc_regions.cpp'),
                                               os.path.join(self.dir, 'ppc_recomp.9.cpp'),
                                               os.path.join(self.dir, 'rsbe01', 'ppc_func_mapping.cpp')])

    def test_deps_windows_paths(self):
        # a drive letter's colon is not the target's; continuation lines and escaped spaces
        d = self.write('a.o.d', 'C:\\o\\a.o: C:\\g\\a.cpp \\\n  C:\\r\\cpu\\ppc_context.h \\\n'
                       '  C:\\Program\\ Files\\LLVM\\stdint.h\n')
        self.assertEqual(b.deps(d), ['C:\\g\\a.cpp', 'C:\\r\\cpu\\ppc_context.h',
                                     'C:\\Program Files\\LLVM\\stdint.h'])

    def test_deps_missing(self):
        self.assertIsNone(b.deps(os.path.join(self.dir, 'none.d')))

    def test_stale(self):
        src, hdr = self.write('a.cpp'), self.write('h.h')
        obj = os.path.join(self.dir, 'a.o')
        self.assertTrue(b.stale(src, obj, obj + '.d'))           # never built
        self.write('a.o')
        self.assertTrue(b.stale(src, obj, obj + '.d'))           # built, but no dependency file
        self.write('a.o.d', f'{obj}: {src} {hdr}\n')
        old = time.time() - 100
        os.utime(src, (old, old))
        os.utime(hdr, (old, old))
        self.assertFalse(b.stale(src, obj, obj + '.d'))          # nothing changed
        os.utime(hdr, None)
        os.utime(obj, (old + 50, old + 50))
        self.assertTrue(b.stale(src, obj, obj + '.d'))           # a header changed
        os.utime(hdr, (old, old))
        os.remove(hdr)
        self.assertTrue(b.stale(src, obj, obj + '.d'))           # a header went away


class PlanTest(unittest.TestCase):
    """--plan: what a build would compile, and whether the library there is what it would make
    (tools/build_game_code.py --check notes such a library as up to date)."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name
        self.gen = os.path.join(self.dir, 'generated', 'melee')
        self.objs = os.path.join(self.dir, 'objs')
        os.makedirs(self.gen)
        os.makedirs(self.objs)
        self.out = os.path.join(self.dir, 'melee.dll')
        self.plan = os.path.join(self.dir, 'plan.json')
        self.srcs = [os.path.join(self.gen, 'ppc_recomp.80003100.cpp'), os.path.join(self.dir, 'game_dll_support.cpp')]
        self.stamp_path = os.path.join(self.objs, 'code_stamp.cpp')
        with open(self.stamp_path, 'w') as f:
            f.write(b.stamp_source('gen:aaaa lib:bbbb'))

    def tearDown(self):
        self.tmp.cleanup()

    def run_plan(self, todo, same_flags=True):
        b.write_plan(self.plan, self.out, self.gen, self.objs, self.srcs + [self.stamp_path], todo, self.stamp_path,
                     same_flags, 'gen:cccc lib:bbbb')
        import json
        with open(self.plan) as f:
            return json.load(f)

    def test_nothing_to_compile_with_its_library(self):
        with open(self.out, 'wb') as f:
            f.write(b'\0code\0gen:aaaa lib:bbbb\0')   # the library holds the stamp its build compiled in
        p = self.run_plan([self.stamp_path])                 # (the stamp file alone doesn't count)
        self.assertEqual(p, {'compile': [], 'files': 2, 'flags_changed': False, 'stamp': 'gen:cccc lib:bbbb',
                             'library_stamp': 'gen:aaaa lib:bbbb'})

    def test_changed_files_listed(self):
        with open(self.out, 'wb') as f:
            f.write(b'gen:aaaa lib:bbbb')
        p = self.run_plan([self.srcs[0], self.srcs[1], self.stamp_path])
        self.assertEqual(p['compile'], ['ppc_recomp.80003100.cpp', 'game_dll_support.cpp'])

    def test_library_from_another_build_isnt_vouched_for(self):
        # a build that failed after writing the new stamp file: the library is an older one
        with open(self.out, 'wb') as f:
            f.write(b'gen:0000 lib:bbbb')
        self.assertIsNone(self.run_plan([])['library_stamp'])
        os.remove(self.out)
        self.assertIsNone(self.run_plan([])['library_stamp'])   # no library at all

    def test_flags_changed(self):
        self.assertTrue(self.run_plan(self.srcs, same_flags=False)['flags_changed'])

    def test_built_stamp(self):
        self.assertEqual(b.built_stamp(self.objs), 'gen:aaaa lib:bbbb')
        self.assertIsNone(b.built_stamp(os.path.join(self.dir, 'none')))


class InstallTest(unittest.TestCase):
    """Putting a new library in place while the program has the old one loaded (Windows
    refuses to overwrite it, but lets it be renamed)."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.out = os.path.join(self.tmp.name, 'brawl.dll')

    def tearDown(self):
        self.tmp.cleanup()

    def put(self, path, text):
        with open(path, 'w') as f:
            f.write(text)

    def test_plain_replace(self):
        self.put(self.out, 'old')
        self.put(self.out + '.tmp', 'new')
        b.install(self.out + '.tmp', self.out)
        self.assertEqual(open(self.out).read(), 'new')
        self.assertEqual(sorted(os.listdir(self.tmp.name)), ['brawl.dll'])

    def test_loaded_library_moves_aside(self):
        self.put(self.out, 'old')
        self.put(self.out + '.tmp', 'new')
        real = os.replace

        def loaded(src, dst):   # overwriting the loaded file fails; renaming it works
            if dst == self.out and os.path.exists(dst) and src.endswith('.tmp'):
                raise PermissionError('in use')
            real(src, dst)
        os.replace = loaded
        try:
            b.install(self.out + '.tmp', self.out)
        finally:
            os.replace = real
        self.assertEqual(open(self.out).read(), 'new')
        aside = [f for f in os.listdir(self.tmp.name) if f.startswith('brawl.dll.old-')]
        self.assertEqual(len(aside), 1)
        self.assertEqual(open(os.path.join(self.tmp.name, aside[0])).read(), 'old')
        # the next build removes it (the program has let go of it by then)
        self.put(self.out + '.tmp', 'newer')
        b.install(self.out + '.tmp', self.out)
        self.assertEqual(sorted(os.listdir(self.tmp.name)), ['brawl.dll'])



class TargetTest(unittest.TestCase):
    """What each target's library is called and linked with (nothing is run)."""

    def test_file_endings(self):
        self.assertEqual({t: b.lib_ext(t) for t in b.TARGET},
                         {'windows': '.dll', 'linux': '.so', 'android': '.so', 'macos': '.dylib'})

    def test_macos_link(self):
        cmd, linker = b.link_command('llvm', 'macos', os.path.join('d', 'xgtst.dylib.tmp'), ['@link.rsp'])
        self.assertEqual(os.path.basename(linker).split('.exe')[0], 'ld64.lld')
        # signed by the linker (Apple silicon loads nothing unsigned), named for its final file, and
        # neither the SDK nor any system library
        self.assertIn('-adhoc_codesign', cmd)
        self.assertEqual(cmd[cmd.index('-install_name') + 1], '@rpath/xgtst.dylib')
        self.assertFalse([c for c in cmd if c.startswith(('-l', '-syslibroot', '-F'))])

    def test_macos_version_is_the_programs(self):
        # (a library for a newer macOS than the program's oldest wouldn't load there)
        with open(os.path.join(b.REPO, 'CMakeLists.txt'), encoding='utf-8') as f:
            self.assertIn(f'CMAKE_OSX_DEPLOYMENT_TARGET "{b.MACOS_MIN}"', f.read())
        self.assertIn(f'--target=arm64-apple-macos{b.MACOS_MIN}', b.TARGET['macos'])

    def test_elf_link_unchanged(self):
        # (no output option: run_linker adds it, in the library's folder)
        cmd, _ = b.link_command('llvm', 'linux', 'o.so', ['a.o'])
        self.assertEqual(cmd[1:], ['-shared', '-z', 'defs', '-z', 'now', 'a.o'])
        cmd, _ = b.link_command('llvm', 'android', 'o.so', ['a.o'])
        self.assertEqual(cmd[1:], ['-shared', '-z', 'defs', '-z', 'now', '-z', 'max-page-size=16384',
                                   '--hash-style=both', 'a.o'])
        cmd, _ = b.link_command('llvm', 'windows', 'o.dll', ['a.o'])
        self.assertEqual(cmd[1:], ['/dll', '/noentry', '/nodefaultlib', '/noimplib', 'a.o'])
        # run_linker tells lld-link from the others by /dll: ld64.lld gets -o too
        cmd, _ = b.link_command('llvm', 'macos', 'o.dylib', ['a.o'])
        self.assertNotIn('/dll', cmd)
        self.assertFalse([c for c in cmd if c == '-o' or c.startswith('/out:')])


def real_llvm():
    """The folder with a clang and lld for this computer's libraries, or None."""
    try:
        llvm = b.find_llvm(None)
    except SystemExit:
        return None
    linker = {'windows': 'lld-link', 'macos': 'ld64.lld'}.get(b.host_target(), 'ld.lld')   # (this computer's)
    return llvm if os.path.exists(os.path.join(llvm, b.exe(linker))) else None


@unittest.skipUnless(real_llvm(), 'no clang and lld here')
class PercentFolderTest(unittest.TestCase):
    """A "%" in a folder's name: lld must never see that name in the path it writes to (run_linker).
    Real builds of a made-up library, in folders called like that."""
    FOLDERS = ('plain', '100% games', 'per%20cent %s')

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.env = dict(os.environ, RECOMP_LLVM=real_llvm())
        self.ext = b.lib_ext(b.host_target())

    def folder(self, name):
        d = os.path.join(self.tmp.name, name)
        os.makedirs(d)
        return d

    def test_game_library(self):
        gen = self.folder('generated')
        for name, text in (('sources.txt', 'ppc_regions.cpp\n'), ('stamp.txt', '0123456789abcdef\n'),
                           ('ppc_regions.cpp',
                            '#include "ppc_context.h"\n'
                            'extern "C" const PPCRegionCode* const g_ppcGameCodes[] = { nullptr };\n'
                            'extern "C" const PPCHostOverride g_ppcHostOverrides[] = { { nullptr, nullptr } };\n')):
            with open(os.path.join(gen, name), 'w') as f:
                f.write(text)
        for name in self.FOLDERS:
            for relative in (False, True):   # (the hub gives full paths, a developer often doesn't)
                with self.subTest(folder=name, relative=relative):
                    d = self.folder(os.path.join('relative' if relative else 'full', name))
                    # (a relative one names another folder than the script runs in: the linker runs in the
                    # library's folder, where a path meant for the script's folder would lead nowhere)
                    out = os.path.join('sub' if relative else d, 'stub' + self.ext)
                    r = subprocess.run([sys.executable, os.path.abspath(b.__file__), '--game', 'stub', '--generated', gen,
                                        '--out', out], cwd=d, env=self.env, capture_output=True, text=True)
                    self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                    self.assertEqual([f for f in sorted(os.listdir(os.path.join(d, os.path.dirname(out)))) if f.startswith('stub')],
                                     ['stub' + self.ext, 'stub' + self.ext + '.objs'])
                    # (a probe that can't be linked only makes the build choose the slower code)
                    self.assertNotIn('linking it failed', r.stdout)

    def test_probe_and_piece(self):
        # the processor probe, and a piece of code found while playing (tools/hot_entry.py)
        import hot_entry
        target = b.host_target()
        cpu = os.path.join(b.REPO, 'runtime', 'cpu')
        clang_cmd, clang = b.tool(real_llvm(), 'clang++')
        for name in self.FOLDERS:
            with self.subTest(folder=name):
                d = self.folder(name)
                probe, piece = os.path.join(d, 'probe' + self.ext), os.path.join(d, 'piece' + self.ext)
                if b.own_target():   # (the processor probe is built on x86-64 PCs only: choose_variant)
                    self.assertIsNone(b.build_probe(clang_cmd, clang, real_llvm(), target, cpu, probe))
                    self.assertTrue(os.path.exists(probe))
                src = os.path.join(d, 'piece.cpp')
                with open(src, 'w') as f:
                    f.write('#include "ppc_context.h"\n'
                            'static void nothing(PPCContext& __restrict, uint8_t* __restrict) {}\n'
                            'extern "C" const PPCFunc g_ppcHotFunc = nothing;\n'
                            'extern "C" const uint32_t g_ppcHotCode[4] = { 0, 0, 0, 0 };\n'
                            'extern "C" const PPCHostOverride g_ppcHostOverrides[] = { { nullptr, nullptr } };\n')
                hot_entry.build(src, piece, d, target, real_llvm())
                self.assertTrue(os.path.exists(piece))


@unittest.skipUnless(real_llvm(), 'no clang and lld here')
class UpdateTest(unittest.TestCase):
    """An update of the program whose files are older than the objects a player's PC made before it. Real builds of a made-up
    library against a copy of the runtime files it uses."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name
        self.ext = '.dll' if os.name == 'nt' else '.so'
        for rel in b.code_stamp.LIB_FILES:
            os.makedirs(os.path.dirname(self.at(rel)), exist_ok=True)
            shutil.copyfile(os.path.join(b.REPO, *rel.split('/')), self.at(rel))
            os.utime(self.at(rel), (1e9, 1e9))
        self.other = 'runtime/audio/other.h'   # (one that the stamp doesn't cover, as the recompiled DSP microcode's)
        self.change(self.other, 'the first version')
        os.makedirs(self.at('gen'))
        for name, text in (('sources.txt', 'ppc_regions.cpp\nsound.cpp\n'), ('stamp.txt', '0123456789abcdef\n'),
                           ('ppc_regions.cpp', '#include "ppc_context.h"\n'
                            'extern "C" const PPCRegionCode* const g_ppcGameCodes[] = { nullptr };\n'
                            'extern "C" const PPCHostOverride g_ppcHostOverrides[] = { { nullptr, nullptr } };\n'),
                           ('sound.cpp', '#include "audio/other.h"\n')):
            with open(self.at('gen/' + name), 'w') as f:
                f.write(text)

    def at(self, rel):
        return os.path.join(self.dir, *rel.split('/'))

    def change(self, rel, word):
        """Another version of a runtime file, which says a word in what is compiled with it. Always of the same old date"""
        path, text = self.at(rel), ''
        os.makedirs(os.path.dirname(path), exist_ok=True)
        if os.path.exists(path):
            with open(path, encoding='utf-8') as f:
                text = f.read().split('// (a test)')[0]
        name = os.path.basename(rel).split('.')[0]
        with open(path, 'w', encoding='utf-8') as f:
            f.write(f'{text}// (a test)\n#ifndef WORD_{name}\n#define WORD_{name}\n'
                    f'static const char s_word_{name}[] __attribute__((used)) = "{word}";\n#endif\n')
        os.utime(path, (1e9, 1e9))

    def command(self):
        return [os.path.abspath(b.__file__), '--game', 'made_up', '--generated', self.at('gen'), '--runtime', self.at('runtime'),
                '--objs', self.at('objs'), '--out', self.at('game' + self.ext), '--llvm', real_llvm()]

    def build(self, *more, code=0):
        r = subprocess.run([sys.executable, *self.command(), *more], capture_output=True, text=True)
        self.assertEqual(r.returncode, code, r.stdout + r.stderr)
        return r.stdout

    def plan(self):
        import build_game_code
        self.build('--plan', self.at('plan'))
        with open(self.at('plan'), encoding='utf-8') as f:
            plan = json.load(f)
        return sorted(plan['compile']), build_game_code.unchanged(plan)

    def words(self):
        with open(self.at('game' + self.ext), 'rb') as f:
            data = f.read()
        return [w for w in ('the first version', 'the second version', 'the third version') if w.encode() in data]

    def notes(self):
        return [n for n in os.listdir(self.at('objs')) if n.endswith(b.USED)]

    def test_only_what_uses_a_changed_file(self):
        self.assertIn('compiling 4 of 4 files', self.build())
        self.assertIn('compiling 0 of 4 files', self.build())
        self.assertEqual(self.plan(), ([], True))
        self.change(self.other, 'the second version')
        self.assertEqual(self.plan(), (['sound.cpp'], False))
        self.assertIn('compiling 1 of 4 files', self.build())
        self.assertEqual(self.words(), ['the second version'])
        self.change('runtime/cpu/ppc_context.h', 'the third version')
        self.assertEqual(self.plan(), (['game_dll_support.cpp', 'ppc_regions.cpp'], False))
        self.assertEqual(self.words(), ['the second version'])   # (a plan changes nothing)
        self.assertIn('compiling 3 of 4 files', self.build())    # (and the new stamp)
        self.assertEqual(self.words(), ['the second version', 'the third version'])
        self.assertIn('compiling 0 of 4 files', self.build())

    def test_objects_from_before_there_were_notes(self):
        # they stay while the folder's stamp names the same runtime files: no game is built again only for the notes
        self.build()
        for n in self.notes():
            os.remove(self.at('objs/' + n))
        self.assertEqual(self.plan(), ([], True))
        self.assertEqual(self.notes(), [])
        self.assertIn('compiling 0 of 4 files', self.build())
        self.assertEqual(len(self.notes()), 4)
        # another runtime: which of them it reaches nobody noted
        for n in self.notes():
            os.remove(self.at('objs/' + n))
        self.change('runtime/cpu/game_dll_stack_probe.h', 'the second version')
        self.assertEqual(self.plan(), (['game_dll_support.cpp', 'ppc_regions.cpp', 'sound.cpp'], False))
        self.assertIn('compiling 4 of 4 files', self.build())

    def test_a_build_that_was_stopped(self):
        # (stopped: one file can't be compiled, the others are) Its first one goes on, and so does one after an update, with nothing
        # of the version before, whether that left notes or not
        def broken(text):
            with open(self.at('gen/ppc_regions.cpp'), 'r+') as f:
                old = f.read()
                f.seek(0)
                f.truncate()
                f.write(text or old.replace('#error\n', ''))
            return '#error\n' + old
        whole = broken('#error\n')[len('#error\n'):]
        self.build(code=1)
        broken(whole)
        self.assertIn('compiling 1 of 4 files', self.build())
        for with_notes, word in ((True, 'the second version'), (False, 'the third version')):
            with self.subTest(with_notes=with_notes):
                for n in () if with_notes else self.notes():
                    os.remove(self.at('objs/' + n))
                self.change('runtime/cpu/ppc_context.h', word)
                broken('#error\n')
                self.build(code=1)
                os.utime(self.at('gen/ppc_regions.cpp'), (1e9, 1e9))
                broken(whole)
                os.utime(self.at('gen/ppc_regions.cpp'), (1e9, 1e9))   # (only the object that isn't there tells)
                self.assertIn('compiling 1 of 4 files', self.build())
                self.assertEqual(self.words(), ['the first version', word])

    def test_its_objects_on_another_disk(self):
        # the folder itself may be a link (a junction on Windows); what a link in it leads to isn't the build's
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        from test_build_rom_code import link_folder
        for name in ('another disk', 'elsewhere'):
            os.makedirs(self.at(name))
        open(self.at('elsewhere/mine.o'), 'w').close()
        link_folder(self.at('objs'), self.at('another disk'))
        link_folder(self.at('objs/link'), self.at('elsewhere'))
        self.build()
        self.change('runtime/cpu/ppc_context.h', 'the second version')
        self.assertIn('compiling 3 of 4 files', self.build())
        self.assertEqual(self.words(), ['the first version', 'the second version'])
        self.assertTrue(os.path.exists(self.at('elsewhere/mine.o')))

    def test_two_builds_at_once(self):
        # the other one always removes a file a little faster
        self.build()
        self.change('runtime/cpu/ppc_context.h', 'the second version')
        real = os.remove

        def remove(path):
            real(path)
            real(path)
        with mock.patch.object(b.os, 'remove', remove), mock.patch.object(sys, 'argv', self.command()), \
                contextlib.redirect_stdout(io.StringIO()) as said:
            b.main()
        self.assertIn('compiling 3 of 4 files', said.getvalue())
        self.assertEqual(self.words(), ['the first version', 'the second version'])

    def test_stopped_before_the_first_file(self):
        # what is noted about the new build must not vouch for the old objects
        self.build()
        for n in self.notes():
            os.remove(self.at('objs/' + n))
        self.change('runtime/cpu/ppc_context.h', 'the second version')
        with mock.patch.object(b, 'ThreadPoolExecutor', side_effect=KeyboardInterrupt), mock.patch.object(sys, 'argv', self.command()), \
                contextlib.redirect_stdout(io.StringIO()):
            self.assertRaises(KeyboardInterrupt, b.main)
        self.assertIn('compiling 4 of 4 files', self.build())
        self.assertEqual(self.words(), ['the first version', 'the second version'])


class CompilerCrashedTest(unittest.TestCase):
    """A crashed compiler is tried again; an error in the code is not (compiler_crashed)."""

    def test_crash_or_error(self):
        self.assertFalse(b.compiler_crashed(0, ''))
        self.assertFalse(b.compiler_crashed(1, 'x.cpp:3:1: error: expected ;'))   # the code's error
        self.assertTrue(b.compiler_crashed(1, 'PLEASE submit a bug report to https://github.com/llvm/llvm-project/issues/'))
        self.assertTrue(b.compiler_crashed(0xC0000005, ''))      # Windows access violation
        self.assertTrue(b.compiler_crashed(-1073741819, ''))     # the same, as a signed exit code
        self.assertTrue(b.compiler_crashed(-11, ''))             # Linux: SIGSEGV

class FindLlvm(unittest.TestCase):
    """The clang folder: the first that has one, and what takes long is only asked when nothing before it has."""
    def test_order(self):
        with tempfile.TemporaryDirectory() as root:
            folders = [os.path.join(root, n) for n in ('given', 'variable', 'path')]
            for f in folders:
                os.makedirs(f)
                open(os.path.join(f, b.exe('clang')), 'w').close()
            given, variable, path = folders
            with mock.patch.object(b, 'REPO', root), mock.patch.dict(os.environ, {'RECOMP_LLVM': variable}), \
                    mock.patch.object(b.shutil, 'which', return_value=os.path.join(path, 'clang')) as which, \
                    mock.patch.object(b.subprocess, 'run', side_effect=AssertionError('asked')):
                self.assertEqual(b.find_llvm(given), given)
                self.assertEqual(b.find_llvm(None), variable)
                self.assertEqual(b.find_llvm(root), variable)     # (no clang in the one given)
                which.assert_not_called()


if __name__ == '__main__':
    unittest.main()
