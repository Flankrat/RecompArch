# SPDX-License-Identifier: GPL-2.0-or-later
"""tools/fetch_toolchain.py and tools/stage_build_kit.py, without the network: what is kept
from an LLVM release, the embeddable Python's search path, the hash check and the kit's file
list (only the project's own committed files)."""
import io
import os
import sys
import tarfile
import tempfile
import unittest
import zipfile

sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..'))
import fetch_toolchain as ft  # noqa: E402
import stage_build_kit as kit  # noqa: E402


class FetchToolchainTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def llvm_tar(self, names):
        """A .tar.zst like LLVM's release: one top folder holding names."""
        path = os.path.join(self.dir, 'clang+llvm-x.tar.zst')
        with tarfile.open(path, 'w:zst') as t:
            for n in names:
                data = n.encode()
                info = tarfile.TarInfo(f'clang+llvm-x/{n}')
                info.size = len(data)
                t.addfile(info, io.BytesIO(data))
        return path

    @unittest.skipIf(sys.version_info < (3, 14), 'needs compression.zstd')
    def test_llvm_keeps_only_the_compiler_linker_and_headers(self):
        inc = f'lib/clang/{ft.LLVM_MAJOR}/include/'
        tar = self.llvm_tar(['bin/clang.exe', 'bin/lld-link.exe', 'bin/clang-tidy.exe', 'bin/lldb.exe',
                             inc + 'stdint.h', inc + 'cuda_wrappers/new', 'lib/LLVMCore.lib'])
        dest = os.path.join(self.dir, 'app')
        ft.extract_llvm(tar, dest, 'windows')
        got = sorted(os.path.relpath(os.path.join(d, f), dest).replace(os.sep, '/')
                     for d, _, fs in os.walk(dest) for f in fs)
        self.assertEqual(got, ['tools/llvm/bin/clang.exe', 'tools/llvm/bin/lld-link.exe',
                               'tools/llvm/' + inc + 'cuda_wrappers/new', 'tools/llvm/' + inc + 'stdint.h'])

    @unittest.skipIf(sys.version_info < (3, 14), 'needs compression.zstd')
    def test_llvm_without_lld_is_refused(self):
        tar = self.llvm_tar(['bin/clang.exe', f'lib/clang/{ft.LLVM_MAJOR}/include/stdint.h'])
        with self.assertRaises(SystemExit):
            ft.extract_llvm(tar, os.path.join(self.dir, 'app'), 'windows')

    def test_python_finds_the_build_scripts(self):
        z = os.path.join(self.dir, 'python-embed.zip')
        with zipfile.ZipFile(z, 'w') as f:
            f.writestr('python.exe', 'x')
            f.writestr('python315._pth', 'python315.zip\n.\n')
            f.writestr('LICENSE.txt', 'PSF')
        dest = os.path.join(self.dir, 'app')
        ft.extract_python(z, dest)
        ft.extract_python(z, dest)                   # again: still listed once
        pth = open(os.path.join(dest, 'python', 'python315._pth')).read().split('\n')
        self.assertEqual(pth.count('../tools'), 1)
        self.assertEqual(open(os.path.join(dest, 'licenses', 'Python-LICENSE.txt')).read(), 'PSF')

    def test_hash_mismatch_stops(self):
        cache = os.path.join(self.dir, 'cache')
        os.makedirs(cache)
        with open(os.path.join(cache, 'f.zip'), 'wb') as f:
            f.write(b'not what was pinned')
        with self.assertRaises(SystemExit):
            ft.fetch('https://example.invalid/f.zip', '0' * 64, cache)   # cached: no download

    def test_everything_shipped_is_pinned(self):
        for name, (url, want) in [*ft.LICENSES.items(), *ft.FILES['windows'].items()]:
            self.assertRegex(want or '', '^[0-9a-f]{64}$', name)
            self.assertTrue(url.startswith('https://'), name)


class StageBuildKitTest(unittest.TestCase):
    def test_kit_is_committed_project_source_only(self):
        files = kit.kit_files()
        self.assertIn('tools/build_generated.py', files)
        self.assertIn('tools/build_game_dll.py', files)
        self.assertIn('runtime/cpu/ppc_context.h', files)
        self.assertIn('runtime/cpu/game_dll_support.cpp', files)
        self.assertTrue(any(f.startswith('recipes/') for f in files))
        self.assertIn('LICENSE', files)
        self.assertIn('CREDITS.md', files)
        for f in files:
            self.assertFalse(f.startswith(('generated/', 'game/', 'out/', 'build/', 'tools/tests/')), f)


if __name__ == '__main__':
    unittest.main()
