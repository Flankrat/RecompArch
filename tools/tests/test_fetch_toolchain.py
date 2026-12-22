# SPDX-License-Identifier: GPL-3.0-or-later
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

    def dev_tar(self, files, links=()):
        """A release-like .tar.zst with files and (name, target) symbolic links."""
        path = os.path.join(self.dir, 'LLVM-x.tar.zst')
        with tarfile.open(path, 'w:zst') as t:
            for n in files:
                data = n.encode()
                info = tarfile.TarInfo(f'LLVM-x/{n}')
                info.size = len(data)
                t.addfile(info, io.BytesIO(data))
            for n, target in links:
                info = tarfile.TarInfo(f'LLVM-x/{n}')
                info.type = tarfile.SYMTYPE
                info.linkname = target
                t.addfile(info)
        return path

    def listing(self, top):
        return sorted(os.path.relpath(os.path.join(d, f), top).replace(os.sep, '/')
                      for d, _, fs in os.walk(top) for f in fs)

    @unittest.skipIf(sys.version_info < (3, 14), 'needs compression.zstd')
    def test_developer_set_windows(self):
        res = f'lib/clang/{ft.LLVM_MAJOR}/'
        tar = self.dev_tar(['bin/clang.exe', 'bin/clang-cl.exe', 'bin/lld.exe', 'bin/llvm-ar.exe', 'bin/llvm-mt.exe',
                            'bin/clang-scan-deps.exe', 'bin/clang-tidy.exe', 'bin/lldb.exe', res + 'include/stdint.h',
                            res + 'lib/windows/clang_rt.builtins-x86_64.lib', 'lib/LLVMCore.lib', 'include/llvm/x.h'])
        out = os.path.join(self.dir, 'dev')
        ft.extract_llvm_developer(tar, out, 'windows', 'f' * 64)
        got = self.listing(out)
        for want in ('bin/clang.exe', 'bin/clang-cl.exe', 'bin/clang++.exe', 'bin/lld-link.exe', 'bin/ld.lld.exe',
                     'bin/llvm-lib.exe', 'bin/llvm-ranlib.exe', 'bin/llvm-mt.exe', 'bin/clang-scan-deps.exe',
                     res + 'include/stdint.h', res + 'lib/windows/clang_rt.builtins-x86_64.lib', ft.DEV_MARK):
            self.assertIn(want, got)
        for not_want in ('bin/clang-tidy.exe', 'bin/lldb.exe', 'lib/LLVMCore.lib', 'include/llvm/x.h'):
            self.assertNotIn(not_want, got)
        # clang-cl is clang under another name (the driver mode comes from the name)
        self.assertEqual(open(os.path.join(out, 'bin', 'clang-cl.exe')).read(), 'bin/clang.exe')
        # again: kept as it is (complete, same archive)
        ft.extract_llvm_developer(tar, out, 'windows', 'f' * 64)
        self.assertEqual(self.listing(out), got)
        # a folder of another archive is not overwritten
        with self.assertRaises(SystemExit):
            ft.extract_llvm_developer(tar, out, 'windows', 'e' * 64)

    @unittest.skipIf(sys.version_info < (3, 14), 'needs compression.zstd')
    def test_developer_set_linux_follows_links(self):
        major = ft.LLVM_MAJOR
        tar = self.dev_tar([f'bin/clang-{major}', 'bin/lld', 'bin/llvm-ar', 'bin/clang-scan-deps',
                            f'lib/clang/{major}/include/stdint.h'],
                           [('bin/clang', f'clang-{major}'), ('bin/clang++', 'clang'), ('bin/ld.lld', 'lld'),
                            ('bin/llvm-ranlib', 'llvm-ar')])
        out = os.path.join(self.dir, 'dev')
        ft.extract_llvm_developer(tar, out, 'linux', 'f' * 64)
        got = self.listing(out)
        for want in ('bin/clang', 'bin/clang++', 'bin/ld.lld', 'bin/llvm-ar', 'bin/llvm-ranlib'):
            self.assertIn(want, got)
        self.assertNotIn(f'bin/clang-{major}', got)
        self.assertEqual(open(os.path.join(out, 'bin', 'clang++')).read(), f'bin/clang-{major}')

    @unittest.skipIf(sys.version_info < (3, 14), 'needs compression.zstd')
    def test_developer_set_needs_the_manifest_tool_on_windows(self):
        tar = self.dev_tar(['bin/clang.exe', 'bin/lld.exe', 'bin/llvm-ar.exe', 'bin/clang-scan-deps.exe',
                            f'lib/clang/{ft.LLVM_MAJOR}/include/stdint.h'])
        with self.assertRaises(SystemExit):
            ft.extract_llvm_developer(tar, os.path.join(self.dir, 'dev'), 'windows', 'f' * 64)

    def test_developer_dir_follows_the_pin(self):
        d = ft.developer_dir(self.dir, 'linux')
        self.assertEqual(os.path.basename(d), f'llvm-{ft.LLVM_VERSION}-linux-dev')
        d = ft.developer_dir(self.dir, 'macos')
        self.assertEqual(os.path.basename(d), f'llvm-{ft.LLVM_VERSION_MACOS}-macos-dev')

    def test_macos_uses_the_same_release_series(self):
        # clang's own headers and the kit's folders are named by the major version
        self.assertEqual(ft.LLVM_VERSION_MACOS.split('.')[0], ft.LLVM_MAJOR)
        self.assertEqual(ft.LLVM_KEEP['macos']['bin/lld'], 'bin/ld64.lld')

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
        for name, (url, want) in [*ft.LICENSES.items(), *ft.FILES['windows'].items(), *ft.FILES['macos'].items()]:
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


class MingwKitTest(unittest.TestCase):
    """The Xbox cores' Windows build kit (no Visual Studio): what is kept from llvm-mingw's release,
    DirectX-Headers, CMake, Ninja and LLVM, and where it goes, from stand-in archives in the cache."""
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.cache = os.path.join(self.tmp.name, 'cache')
        self.dest = os.path.join(self.tmp.name, 'app')
        os.makedirs(self.cache)

    def tearDown(self):
        self.tmp.cleanup()

    def zip(self, name, files):
        path = os.path.join(self.cache, name)
        with zipfile.ZipFile(path, 'w') as z:
            for n in files:
                z.writestr(n, n)
        return name

    def tar(self, name, files, mode):
        path = os.path.join(self.cache, name)
        with tarfile.open(path, mode) as t:
            for n in files:
                data = n.encode()
                info = tarfile.TarInfo(n)
                info.size = len(data)
                t.addfile(info, io.BytesIO(data))
        return name

    @unittest.skipIf(sys.version_info < (3, 14), 'needs compression.zstd')
    def test_kit_layout(self):
        from unittest import mock
        top = f'llvm-mingw-{ft.LLVM_MINGW}-ucrt-x86_64/'
        mingw = self.zip('mingw.zip', [
            top + 'include/windows.h', top + 'include/c++/v1/vector',
            top + 'x86_64-w64-mingw32/lib/libc++.a', top + 'x86_64-w64-mingw32/lib/libkernel32.a',
            top + 'x86_64-w64-mingw32/bin/libc++.dll',                     # (not kept: linked statically)
            top + 'x86_64-w64-mingw32/share/mingw32/COPYING.MinGW-w64.txt',
            top + 'aarch64-w64-mingw32/lib/libc++.a',                      # (other targets: not kept)
            top + f'lib/clang/{ft.LLVM_MAJOR}/lib/windows/{ft.BUILTINS}',
            top + 'bin/clang.exe',                                         # (llvm-mingw's clang: not used)
            top + 'LICENSE.TXT'])
        dxh = f'DirectX-Headers-{ft.DXH_VERSION}/'
        dx = self.tar('dxh.tar.gz', [dxh + 'include/directx/d3d12.h', dxh + 'include/dxguids/dxguids.h',
                                     dxh + 'LICENSE', dxh + 'src/dxguids.cpp'], 'w:gz')
        ctop = f'cmake-{ft.CMAKE_VERSION}-windows-x86_64/'
        share = f'share/cmake-{ft.CMAKE_VERSION.rsplit(".", 1)[0]}/'
        cm = self.zip('cmake.zip', [ctop + 'bin/cmake.exe', ctop + 'bin/cmake-gui.exe', ctop + share + 'Modules/X.cmake',
                                    ctop + share + 'Help/manual/cmake.1.rst',
                                    ctop + 'doc/cmake/LICENSE.rst', ctop + 'doc/cmake/html/index.html',
                                    ctop + 'doc/cmake/CMake.qch'])
        nj = self.zip('ninja.zip', ['ninja.exe'])
        llvm = self.tar('llvm.tar.zst', ['clang+llvm-x/bin/llvm-ar.exe', 'clang+llvm-x/bin/clang.exe'], 'w:zst')
        files = {'llvm-mingw': ('u1', None, mingw), 'directx-headers': ('u2', None, dx),
                 'cmake': ('u3', None, cm), 'ninja': ('u4', None, nj)}
        with mock.patch.dict(ft.MINGW_FILES, files), mock.patch.dict(ft.MINGW_LICENSES, clear=True), \
                mock.patch.dict(ft.FILES['windows'], {'llvm': ('https://x/llvm.tar.zst', None)}):
            ft.stage_mingw_kit(self.dest, self.cache)
            # a second run keeps the complete sysroot in the cache (and stages again)
            ft.stage_mingw_kit(self.dest, self.cache)
        has = lambda *p: os.path.exists(os.path.join(self.dest, *p))
        self.assertTrue(has('tools', 'mingw', 'include', 'c++', 'v1', 'vector'))
        self.assertTrue(has('tools', 'mingw', 'x86_64-w64-mingw32', 'lib', 'libc++.a'))
        self.assertTrue(has('tools', 'mingw', 'directx', 'd3d12.h'))
        self.assertTrue(has('tools', 'mingw', 'directx', 'dxguids', 'dxguids.h'))
        self.assertTrue(has('tools', 'llvm', 'lib', 'clang', ft.LLVM_MAJOR, 'lib', 'windows', ft.BUILTINS))
        self.assertTrue(has('tools', 'llvm', 'bin', 'llvm-ar.exe'))
        self.assertTrue(has('tools', 'cmake', 'bin', 'cmake.exe'))
        self.assertTrue(has('tools', 'cmake', *share.split('/'), 'Modules', 'X.cmake'))
        self.assertTrue(has('tools', 'ninja', 'ninja.exe'))
        for lic in (('mingw-w64', 'COPYING.MinGW-w64.txt'), ('llvm-mingw-LICENSE.txt',),
                    ('DirectX-Headers-LICENSE.txt',), ('cmake', 'LICENSE.rst'), ('README-build-kit.txt',)):
            self.assertTrue(has('licenses', *lic), lic)
        for gone in (('tools', 'mingw', 'x86_64-w64-mingw32', 'bin'), ('tools', 'mingw', 'aarch64-w64-mingw32'),
                     ('tools', 'mingw', 'bin'), ('tools', 'cmake', 'bin', 'cmake-gui.exe'),
                     ('tools', 'cmake', *share.split('/'), 'Help'),
                     ('licenses', 'cmake', 'html'), ('licenses', 'cmake', 'CMake.qch'),
                     ('tools', 'mingw', 'licenses'), ('tools', 'mingw', ft.MINGW_MARK)):
            self.assertFalse(has(*gone), gone)

    def test_mingw_folder_names_its_pins(self):
        d = os.path.basename(ft.mingw_dir(self.cache))
        self.assertIn(ft.LLVM_MINGW, d)
        self.assertIn(ft.DXH_VERSION, d)
        for name, (url, sha, _) in ft.MINGW_FILES.items():
            self.assertTrue(url.startswith('https://'), name)
            self.assertRegex(sha, '^[0-9a-f]{64}$', name)


if __name__ == '__main__':
    unittest.main()
