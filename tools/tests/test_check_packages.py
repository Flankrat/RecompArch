# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/check_packages.py: made-up values in made-up packages are found however they are packed and
written, in C and in Python alike; what can't be read is never called clean; the packaging scripts run it.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import contextlib
import io
import os
import sys
import tempfile
import unittest
from unittest import mock

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TOOLS)
import check_packages as cp  # noqa: E402


class CheckPackagesTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name

    def package(self, name, data):
        path = os.path.join(self.dir, name)
        with open(path, 'wb') as f:
            f.write(data)
        return path

    def main(self, *args, keys=None):
        with contextlib.redirect_stdout(io.StringIO()) as said:
            with mock.patch.object(cp.known, 'KEYS', keys or cp.known.KEYS):
                code = cp.main([*args, '--jobs', '2'])
        return code, said.getvalue()

    def test_every_form_is_found_and_both_searches_agree(self):
        cases, keys = cp.self_test_cases()
        exe = cp.compile_scanner(self.dir)
        # one package with all of them: the same finds at the same places, in C and in Python
        data = cp.zipped(cases)
        slow = cp.check([('all', data)], keys, None, 2)
        for what in cases:
            self.assertTrue([f for f in slow[0] if f.startswith(f'KEY made up') and f'all!{what}!' in f], what)
        if exe is None:
            self.skipTest('no compiler, or no processor, for the part in C')
        self.assertEqual(cp.check([('all', data)], keys, exe, 2), slow)

    def test_the_answer(self):
        cases, keys = cp.self_test_cases()
        bad = self.package('bad.zip', cases['a zip in a zip in a tar.xz'])
        good = self.package('good.zip', cp.zipped({'a.txt': b'nothing', 'cores/x360/sdk/include/simde/simde-aes.h': b'aes_init('}))
        code, said = self.main(good, keys=keys)
        self.assertEqual(code, 0, said)
        self.assertIn('good.zip: 3 files', said)
        code, said = self.main(good, bad, keys=keys)
        self.assertEqual(code, 1, said)
        self.assertIn('KEY made up: bad.zip!a!kit.zip!lib.so at offset', said)
        for value in (cp.made_up('a made-up key of this check'), cp.made_up('a longer made-up key', 32)):
            self.assertNotIn(value.hex(), said)

    def test_what_cannot_be_read_is_not_clean(self):
        whole = cp.zipped({'a.txt': b'x' * 1000})
        for path in (self.package('cut.zip', whole[:-30]), self.package('in.zip', cp.zipped({'kit.zip': whole[:-30]})),
                     os.path.join(self.dir, 'none.zip')):
            code, said = self.main(path)
            self.assertEqual(code, 2, said)
            self.assertIn('NOT CHECKED', said)
        # under any name inside a package: damaged, with a password, without files, of a kind it can't open
        locked = bytearray(whole)
        locked[6] |= 1                               # (the "encrypted" flag, in both of a zip's lists)
        locked[locked.index(b'PK\1\2') + 8] |= 1
        inside = {'cut': whole[:-30], 'locked': bytes(locked), 'no files': cp.zipped({}), 'tar': cp.tarred({}), 'gz': b'\x1f\x8b\x08' + b'x' * 50,
                  '7z': b'7z\xbc\xaf\x27\x1c' + b'x' * 50, 'lzma': b']\0\0\x80\0' + b'\xff' * 8 + b'x' * 50, 'a.lzma': b'x', 'b.zip': b''}
        for name, data in inside.items():
            code, said = self.main(self.package('p.zip', cp.zipped({'a.txt': b'nothing', name: data})))
            self.assertEqual(code, 2, f'{name}: {said}')
            self.assertIn(f'NOT CHECKED: p.zip!{name}', said)
        for name, data in (('text.zip', b'no archive'), ('text', b'no archive'), ('bz', b'BZhello'), ('nothing.zip', b''), ('no files.zip', cp.zipped({}))):
            code, said = self.main(self.package(name, data))
            self.assertEqual(code, 2, f'{name}: {said}')
            self.assertIn('NOT CHECKED', said)
        # (a file inside that is empty, or only starts a little like an archive, is an ordinary file)
        code, said = self.main(self.package('fine.zip', cp.zipped({'__init__.py': b'', 'a': b'BZ', 'b': b'BZhello', 'c': b'\x1f\x8b', 'd': b']\0\0'})))
        self.assertEqual(code, 0, said)
        os.mkdir(os.path.join(self.dir, 'empty'))
        self.assertEqual(self.main(os.path.join(self.dir, 'empty'))[0], 2)

    def test_a_search_that_finds_nothing_is_noticed(self):
        good = self.package('good.zip', cp.zipped({'a.txt': b'nothing'}))
        with mock.patch.object(cp, 'check', return_value=([], 1, 1)):
            code, said = self.main(good)
        self.assertEqual(code, 2)
        self.assertIn('self-test FAILED', said)

    def test_an_empty_licence_text_is_none(self):
        for text, bad in ((b'the licence', False), (b'', True), (b' \r\n', True)):
            code, said = self.main(self.package('p.zip', cp.zipped({'RecompArch.exe': b'x', 'licenses/zlib-LICENSE.txt': text})))
            self.assertEqual('licenses/zlib-LICENSE.txt is missing' in said, bad, said)

    def test_source_that_decrypts(self):
        files = {'app/runtime/install/npdrm.cpp': True, 'app/cores/xbox/host/x_decrypt.c': True, 'app/runtime/cpu/ppc_context.h': False,
                 'app/cores/xbox/xboxrecomp/src/kernel/crypto.c': False, 'app/tools/game_icon.py': False}
        code, said = self.main(self.package('p.zip', cp.zipped({name: b'int x;' for name in files})))
        self.assertEqual(code, 1, said)
        for name, bad in files.items():
            self.assertEqual('KEY CODE: p.zip!' + name in said, bad, name)

    def test_text_over_the_border_of_two_pieces(self):
        cases, keys = cp.self_test_cases()
        with mock.patch.object(cp, 'TEXT_STEP', 5000):
            text = b' ' * 4990 + cp.made_up('a made-up key of this check').hex().encode()
            path = self.package('t', text)
            hits = [cp.look_text((path, at, {bytes.fromhex(h): i for i, h in enumerate(keys)}))[1] for at in (0, 5000)]
        self.assertEqual(hits, [[0], []])

    def test_the_packaging_scripts_run_it(self):
        for name, after in (('package_all.ps1', 'make_update_files.py'), ('package_linux_hub.sh', 'make_update_files.py'),
                            ('package_android.sh', 'assembleRelease')):
            with open(os.path.join(TOOLS, name), encoding='utf-8') as f:
                text = f.read()
            self.assertGreater(text.find('check_packages.py'), text.rfind(after), name)


if __name__ == '__main__':
    unittest.main()
