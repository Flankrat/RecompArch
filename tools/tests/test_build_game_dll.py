# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/build_game_dll.py: the source list and the incremental check (clang dependency files)."""
import os
import sys
import tempfile
import time
import unittest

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
        cmd, _ = b.link_command('llvm', 'linux', 'o.so', ['a.o'])
        self.assertEqual(cmd[1:], ['-shared', '-z', 'defs', '-z', 'now', '-o', 'o.so', 'a.o'])
        cmd, _ = b.link_command('llvm', 'android', 'o.so', ['a.o'])
        self.assertEqual(cmd[1:], ['-shared', '-z', 'defs', '-z', 'now', '-z', 'max-page-size=16384',
                                   '--hash-style=both', '-o', 'o.so', 'a.o'])
        cmd, _ = b.link_command('llvm', 'windows', 'o.dll', ['a.o'])
        self.assertEqual(cmd[1:], ['/dll', '/noentry', '/nodefaultlib', '/noimplib', '/out:o.dll', 'a.o'])


class CompilerCrashedTest(unittest.TestCase):
    """A crashed compiler is tried again; an error in the code is not (compiler_crashed)."""

    def test_crash_or_error(self):
        self.assertFalse(b.compiler_crashed(0, ''))
        self.assertFalse(b.compiler_crashed(1, 'x.cpp:3:1: error: expected ;'))   # the code's error
        self.assertTrue(b.compiler_crashed(1, 'PLEASE submit a bug report to https://github.com/llvm/llvm-project/issues/'))
        self.assertTrue(b.compiler_crashed(0xC0000005, ''))      # Windows access violation
        self.assertTrue(b.compiler_crashed(-1073741819, ''))     # the same, as a signed exit code
        self.assertTrue(b.compiler_crashed(-11, ''))             # Linux: SIGSEGV

if __name__ == '__main__':
    unittest.main()
