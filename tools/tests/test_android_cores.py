# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/android_cores.py (the Android app's Xbox 360 build kit; batch 12 stage 3): what
prepare() links into place in a made-up kit and native library folder, what it reports missing,
the configure options, the memory-bound job count, and tools/build_xbox_code.py's Android branch
refusing an incomplete kit and the original Xbox with a reason. No phone, compiler or game is
needed (symbolic links: not on Windows).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import android_cores    # noqa: E402
import build_xbox_code  # noqa: E402


def touch(path, text=''):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8') as f:
        f.write(text)


@unittest.skipIf(os.name == 'nt', 'symbolic links (the phone is Linux)')
class PrepareTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.root = os.path.join(self.dir, 'files')
        self.native = os.path.join(self.dir, 'native')
        for name in list(android_cores.PROGRAMS.values()) + ['librexkernel.so', 'libSDL3.so', 'libc++_shared.so']:
            touch(os.path.join(self.native, name))
        tc = android_cores.toolchain_root(self.root)
        touch(os.path.join(tc, 'sysroot', 'usr', 'include', 'stdio.h'))
        touch(os.path.join(tc, 'lib', 'clang', '23', 'include', 'stddef.h'))
        touch(os.path.join(android_cores.cmake_root(self.root), 'Modules', 'CMake.cmake'))
        touch(os.path.join(self.root, 'cores', 'x360', 'sdk', android_cores.NATIVE_LIBS), 'librexkernel.so\nlibSDL3.so\n')
        env = {'RECOMP_NATIVE_DIR': self.native, 'RECOMP_LLVM_DRIVER': os.path.join(self.native, 'libllvm.so')}
        p = mock.patch.dict(os.environ, env)
        p.start()
        self.addCleanup(p.stop)

    def test_links_everything_into_place(self):
        self.assertEqual(android_cores.prepare(self.root), [])
        tc = android_cores.toolchain_root(self.root)
        for n in android_cores.LLVM_NAMES:
            self.assertEqual(os.readlink(os.path.join(tc, 'bin', n)), os.path.join(self.native, 'libllvm.so'))
        sdk = os.path.join(self.root, 'cores', 'x360', 'sdk')
        self.assertEqual(os.readlink(os.path.join(sdk, 'lib', 'librexkernel.so')), os.path.join(self.native, 'librexkernel.so'))
        self.assertEqual(os.readlink(os.path.join(sdk, 'bin', 'rexglue')), os.path.join(self.native, 'librexglue_codegen.so'))
        self.assertEqual(os.readlink(os.path.join(tc, 'sysroot', 'usr', 'lib', 'aarch64-linux-android', 'libc++_shared.so')),
                         os.path.join(self.native, 'libc++_shared.so'))
        # no link to a folder (the app's kit unpack removes folders; a linked one would take its target)
        for d, dirs, files in os.walk(self.root):
            for x in dirs:
                self.assertFalse(os.path.islink(os.path.join(d, x)), os.path.join(d, x))

    def test_an_app_update_moves_the_native_folder(self):
        android_cores.prepare(self.root)
        moved = os.path.join(self.dir, 'native2')
        shutil.copytree(self.native, moved)
        with mock.patch.dict(os.environ, {'RECOMP_NATIVE_DIR': moved, 'RECOMP_LLVM_DRIVER': os.path.join(moved, 'libllvm.so')}):
            self.assertEqual(android_cores.prepare(self.root), [])
        sdk = os.path.join(self.root, 'cores', 'x360', 'sdk')
        self.assertEqual(os.readlink(os.path.join(sdk, 'lib', 'libSDL3.so')), os.path.join(moved, 'libSDL3.so'))
        self.assertEqual(os.readlink(os.path.join(android_cores.toolchain_root(self.root), 'bin', 'clang')),
                         os.path.join(moved, 'libllvm.so'))

    def test_missing_parts_are_named(self):
        os.remove(os.path.join(self.native, 'libcmake.so'))
        shutil.rmtree(android_cores.cmake_root(self.root))
        missing = ' '.join(android_cores.prepare(self.root))
        self.assertIn('libcmake.so', missing)
        self.assertIn("CMake's modules", missing)

    def test_a_library_the_kit_lists_but_the_apk_lacks(self):
        os.remove(os.path.join(self.native, 'libSDL3.so'))
        self.assertTrue(any('libSDL3.so' in m for m in android_cores.prepare(self.root)))

    def test_configure_options(self):
        args = android_cores.cmake_args(self.root)
        tf = [a for a in args if a.startswith('-DCMAKE_TOOLCHAIN_FILE=')][0].split('=', 1)[1]
        with open(tf, encoding='utf-8') as f:
            text = f.read()
        self.assertIn('set(ANDROID_HOST_TAG linux-x86_64)', text)
        self.assertIn('android.toolchain.cmake', text)
        for want in ('-DANDROID_ABI=arm64-v8a', '-DANDROID_PLATFORM=android-33', '-DANDROID_STL=c++_shared',
                     '-DCMAKE_SYSTEM_VERSION=33'):
            self.assertIn(want, args)
        tool = [a for a in args if a.startswith('-DRECOMP_REXGLUE_HOST_TOOL=')][0]
        self.assertTrue(tool.endswith('cores/x360/sdk/bin/rexglue'))   # (the link, not the moving native path)
        env = android_cores.environment(self.root, {})
        self.assertEqual(env['RECOMP_CMAKE_ROOT'], android_cores.cmake_root(self.root))
        self.assertTrue(env['LD_LIBRARY_PATH'].startswith(self.native))


class JobsTest(unittest.TestCase):
    def meminfo(self, kb):
        return mock.mock_open(read_data=f'MemTotal: 16000000 kB\nMemAvailable: {kb} kB\n')

    def test_memory_bounds_the_jobs(self):
        with mock.patch('builtins.open', self.meminfo(12 * 1024 * 1024)):
            self.assertEqual(android_cores.jobs(8), 6)     # 12 GB free: half of it, 1 GB a compile
        with mock.patch('builtins.open', self.meminfo(48 * 1024 * 1024)):
            self.assertEqual(android_cores.jobs(8), 8)     # enough memory: one per processor
        with mock.patch('builtins.open', self.meminfo(1024 * 1024)):
            self.assertEqual(android_cores.jobs(8), 1)     # little memory: still one

    def test_no_meminfo(self):
        with mock.patch('builtins.open', side_effect=OSError):
            self.assertEqual(android_cores.jobs(8), 4)


class BuildFolderTest(unittest.TestCase):
    """A stopped build goes on where it was: the folder isn't removed, nor set up again for nothing."""
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.bld = os.path.join(self.dir, 'b')
        self.src, self.tc = os.path.join(self.dir, 's'), os.path.join(self.dir, 'tc.cmake')

    def cache(self, extra=''):
        touch(os.path.join(self.bld, 'CMakeCache.txt'),
              f'CMAKE_HOME_DIRECTORY:INTERNAL={self.src}\nCMAKE_CACHEFILE_DIR:INTERNAL={self.bld}\n'
              f'CMAKE_TOOLCHAIN_FILE:FILEPATH={self.tc}\n{extra}')

    def test_toolchain_build_kept(self):
        self.cache()   # (no CMAKE_C_COMPILER: the NDK's toolchain file names it)
        build_xbox_code.fresh_build_dir(self.bld, self.src, '/x/clang', self.tc)
        self.assertTrue(os.path.exists(os.path.join(self.bld, 'CMakeCache.txt')))

    def test_other_toolchain_starts_afresh(self):
        self.cache()
        build_xbox_code.fresh_build_dir(self.bld, self.src, '/x/clang', os.path.join(self.dir, 'other.cmake'))
        self.assertFalse(os.path.exists(self.bld))

    def test_configured_once(self):
        cmd = ['cmake', '-S', self.src, '-B', self.bld, '-DA=1']
        self.cache()
        touch(os.path.join(self.bld, 'build.ninja'))
        self.assertTrue(build_xbox_code.configure_again(self.bld, cmd))
        build_xbox_code.configured(self.bld, cmd)
        self.assertFalse(build_xbox_code.configure_again(self.bld, cmd))
        self.assertTrue(build_xbox_code.configure_again(self.bld, cmd + ['-DB=2']))
        os.remove(os.path.join(self.bld, 'build.ninja'))
        self.assertTrue(build_xbox_code.configure_again(self.bld, cmd))


class BuildRefusesTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        p = mock.patch.dict(os.environ, {'RECOMP_BUILD_FOR': 'android', 'RECOMP_NATIVE_DIR': os.path.join(self.dir, 'none'),
                                         'RECOMP_LLVM_DRIVER': os.path.join(self.dir, 'none', 'libllvm.so')})
        p.start()
        self.addCleanup(p.stop)

    def status(self, game):
        st = os.path.join(self.dir, 'status')
        rc = build_xbox_code.main(['--game', game, '--out', os.path.join(self.dir, 'g.so'), '--status', st,
                                   '--work', os.path.join(self.dir, 'w')])
        with open(st, encoding='utf-8') as f:
            return rc, f.read()

    def test_incomplete_kit(self):
        rc, text = self.status('freeriders')
        self.assertEqual(rc, 1)
        self.assertTrue(text.startswith('failed '))
        self.assertIn('build kit is incomplete', text)
        self.assertIn('libcmake.so', text)

    def test_original_xbox_not_yet(self):
        rc, text = self.status('sonicriders')
        self.assertEqual(rc, 1)
        self.assertIn("original Xbox isn't built on Android yet", text)


if __name__ == '__main__':
    unittest.main()
