# SPDX-License-Identifier: GPL-3.0-or-later
"""The files signed updates rest on (docs/signed-updates.md): the public keys built into the program
(runtime/update/update_keys.inc), the list of addresses (tools/update_addresses.txt), and that no
private update key is in the repository.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
KEYS = os.path.join(ROOT, 'runtime', 'update', 'update_keys.inc')


def key_lines(text):
    """The lines that aren't comments."""
    return [line for line in text.splitlines() if line.strip() and not line.lstrip().startswith('//')]


class UpdateKeys(unittest.TestCase):
    def test_public_keys(self):
        with open(KEYS, encoding='utf-8') as f:
            lines = key_lines(f.read())
        if not lines:
            return   # no signed updates yet: the owner hasn't made his keys
        found = []
        for line in lines:
            m = re.fullmatch(r'\s*\{ "([0-9a-f]{64})", (true|false) \},(\s*//.*)?', line)
            self.assertIsNotNone(m, f'not a key line: {line}')
            found.append(m.groups()[:2])
        self.assertEqual(len({k for k, _ in found}), len(found), 'a key is listed twice')
        self.assertTrue(any(spare == 'false' for _, spare in found), 'no main key')
        self.assertTrue(any(spare == 'true' for _, spare in found), 'no spare key: losing the main key would end updates')

    def test_no_private_key(self):
        # the first line of a key file, put together here so this file doesn't hold it
        mark = b'recomparch-update-' + b'key 1\nkind '
        names = subprocess.run(['git', 'ls-files', '-z'], cwd=ROOT, capture_output=True, check=True).stdout.split(b'\0')
        for name in filter(None, names):
            path = os.path.join(ROOT, os.fsdecode(name))
            if os.path.isfile(path) and os.path.getsize(path) < 1 << 20:
                with open(path, 'rb') as f:
                    self.assertNotIn(mark, f.read().replace(b'\r\n', b'\n'), f'{path} is a private update key file')

    def test_addresses(self):
        with open(os.path.join(ROOT, 'tools', 'update_addresses.txt'), encoding='utf-8') as f:
            lines = [line.split() for line in f if line.strip() and not line.startswith('#')]
        self.assertTrue(lines)
        for line in lines:
            self.assertEqual(len(line), 2)
            self.assertIn(line[0], ('github', 'static'))
            self.assertRegex(line[1], r'^https://[A-Za-z0-9.-]+\.[A-Za-z0-9-]+(/[A-Za-z0-9._-]+)*$')

    def test_list_says_when_it_was_made(self):
        with tempfile.TemporaryDirectory() as d:
            os.mkdir(os.path.join(d, 'RecompArch'))
            with open(os.path.join(d, 'RecompArch', 'a.txt'), 'wb') as f:
                f.write(b'abc')
            out = os.path.join(d, 'files.json')
            subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'make_update_files.py'), '--dir', os.path.join(d, 'RecompArch'),
                            '--version', 'v0.0.1', '--manifest', out], check=True, capture_output=True)
            with open(out, encoding='utf-8') as f:
                j = json.load(f)
            self.assertGreater(j['built'], 1700000000)
            self.assertEqual(j['files'], [{'path': 'a.txt', 'size': 3, 'sha256': hashlib.sha256(b'abc').hexdigest()}])


if __name__ == '__main__':
    unittest.main()
