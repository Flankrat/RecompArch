# SPDX-License-Identifier: GPL-3.0-or-later
"""Fails when a file of the repository holds a console's key: every 16 bytes written out in a
source or text file (hex digits, byte or word lists, \\x escapes, base64) and every 16 bytes of
the small binary files are hashed and compared with the SHA-256 of known keys. Only hashes are
kept here; a hash can't be turned back into its key. A key a console needs is the player's own
(as the Wii common key, runtime/install/wii_key.h) and never belongs in the repository.

  python -m unittest discover -s tools/tests      (from the repo root)
  python tools/tests/test_no_console_keys.py --built PATH...
                    built files (a folder: every file below it), read byte by byte whatever
                    their size, on every processor; exit code 1 if one holds a key
"""
import base64
import contextlib
import hashlib
import io
import multiprocessing
import os
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

KEYS = {   # SHA-256 of the key: what it is
    'de38aeab4fe0c36d828a47e6fd315100e7ce234d3b00aa25e6ad6f5ff2824af8': 'Wii common key',
    # (the common keys of the Wii's other models and of development consoles)
    'b9f42ca27a1e178f0f14ebf1a05d486fa8db8d08875336c4e6e8dfae29f2901c': 'Wii common key, Korean',
    'd830ec964297fdd5a23862d8c8ac851b41ec071e0039abae10f51d5cc8e74308': 'Wii common key, vWii',
    '5d8ab8193c88627d542cb1130d729e632222011c851ae390976ad7fe237c3a6a': 'Wii development common key',
    '0782e32d34977f87fd2173c8aa151b7df75ba13430056de419195251e7506fd7': 'Wii development common key, Korean',
    '53eeeb878e77a8929ab8bc684fdeb621cdede69d8cc88ec8761d8609d71f12a6': 'Wii development common key, vWii',
    'a0bd3f5f56adf2b0238a2702c0c0cd8548fb34b3dc19345943dc011010723fe4': 'Xbox 360 executable key',
    '0319110bc9489692b500dc9c4cf7ff1c858118f79e76253a645b98e27d5d7279': 'Xbox 360 executable key',
    'fc5ee3cfbc513db746715ee70e6b3401283cb52eaca9798c0aa7357447eab3f2': 'Xbox 360 executable key',
    '9e119c1592378d53a7668b6f78b2fba5f3b18e91b1dd27a46aa59f5f49c4f79f': 'Xbox 360 system key 0x19',
    '1a72b88d221c082760ed12c747a6b56c0a2c506f577b083cd5b8fa9a3aa96619': 'Xbox 360 system key',
}
BINARY_LIMIT = 2 << 20   # a larger binary file (a font, a compressed table) is not read byte by byte

HEX = re.compile(rb'[0-9A-Fa-f]{32,}')
GAP = rb'''[\s,{}()\[\]<>;|"'\\]{1,40}'''                 # what stands between the numbers of a list
LISTS = [(n, re.compile(rb'(?:0[xX][0-9A-Fa-f]{%d}(?:[uU]?[lL]{0,2})%s){%d,}0[xX][0-9A-Fa-f]{%d}' % (2 * n, GAP, 16 // n - 1, 2 * n)))
         for n in (1, 2, 4, 8)]
SPACED = re.compile(rb'(?:[0-9A-Fa-f]{2}[ :-]){15,}[0-9A-Fa-f]{2}')      # "01 02 03 ..." as a hex dump
ESCAPES = re.compile(rb'(?:\\x[0-9A-Fa-f]{2}){16,}')
BASE64 = re.compile(rb'(?<![A-Za-z0-9+/])[A-Za-z0-9+/]{22}==')


def candidates(data):
    """Every 16 bytes written out in data (a text file's bytes)."""
    for m in HEX.finditer(data):
        s = m.group()
        for i in range(len(s) - 31):
            yield bytes.fromhex(s[i:i + 32].decode())
    for size, pattern in LISTS:
        for m in pattern.finditer(data):
            words = [bytes.fromhex(w.decode()) for w in re.findall(rb'0[xX]([0-9A-Fa-f]{%d})' % (2 * size), m.group())]
            for order in ((words,) if size == 1 else (words, [w[::-1] for w in words])):   # both byte orders
                run = b''.join(order)
                for i in range(0, len(run) - 15, size):
                    yield run[i:i + 16]
    for m in SPACED.finditer(data):
        run = bytes.fromhex(re.sub(rb'[ :-]', b'', m.group()).decode())
        for i in range(len(run) - 15):
            yield run[i:i + 16]
    for m in ESCAPES.finditer(data):
        run = bytes.fromhex(m.group().replace(b'\\x', b'').decode())
        for i in range(len(run) - 15):
            yield run[i:i + 16]
    for m in BASE64.finditer(data):
        yield base64.b64decode(m.group())


def find(data, keys=KEYS):
    """The names of the keys data holds."""
    seen, found = set(), set()
    if b'\0' in data[:8192]:                       # a binary file: its own bytes
        if len(data) > BINARY_LIMIT:
            return found
        pieces = (data[i:i + 16] for i in range(len(data) - 15))
    else:
        pieces = candidates(data)
    for p in pieces:
        if p not in seen:
            seen.add(p)
            name = keys.get(hashlib.sha256(p).hexdigest())
            if name:
                found.add(name)
    return found


def scan_piece(piece):
    """Part of a built file: (path, first byte, bytes to start a key at, keys) -> the keys in it."""
    path, start, length, keys = piece
    with open(path, 'rb') as f:
        f.seek(start)
        data = f.read(length + 15)
    sha, found = hashlib.sha256, set()
    known = {bytes.fromhex(h) for h in keys}
    for i in range(len(data) - 15):
        d = sha(data[i:i + 16]).digest()
        if d in known:
            found.add(keys[d.hex()])
    return path, found


def scan_built(paths, keys=KEYS):
    """0 when no built file below paths holds a key, else 1; says what it read."""
    files = []
    for p in paths:
        files += [os.path.join(r, f) for r, _, names in os.walk(p) for f in names] if os.path.isdir(p) else [p]
    files = [f for f in files if os.path.isfile(f) and not os.path.islink(f)]
    if not files:
        print('no files in ' + ', '.join(paths))
        return 1
    step = 1 << 20
    pieces = [(f, at, step, keys) for f in files for at in range(0, max(os.path.getsize(f), 1), step)]
    bad = {}
    with multiprocessing.Pool() as pool:
        for path, found in pool.imap_unordered(scan_piece, pieces):
            if found:
                bad.setdefault(path, set()).update(found)
    for f in files:
        print(f'{f}: {os.path.getsize(f)} bytes: ' + (', '.join(sorted(bad[f])) if f in bad else 'no key'))
    return 1 if bad else 0


def tracked():
    """The repository's files (git's list; a tree without git has nothing to check)."""
    r = subprocess.run(['git', '-C', ROOT, 'ls-files', '-z'], capture_output=True)
    return [p for p in r.stdout.decode('utf-8').split('\0') if p] if r.returncode == 0 else []


class NoConsoleKeysTest(unittest.TestCase):
    def test_repository_holds_no_key(self):
        files = tracked()
        if not files:
            self.skipTest('not a git checkout')
        bad = []
        for rel in files:
            path = os.path.join(ROOT, *rel.split('/'))
            if os.path.isfile(path):
                with open(path, 'rb') as f:
                    bad += [f'{rel}: {name}' for name in find(f.read())]
        self.assertEqual(bad, [], 'a console key is written in these files')

    def test_a_key_is_found_however_it_is_written(self):
        key = hashlib.sha256(b'a made-up key for this test').digest()[:16]   # not a console's
        keys = {hashlib.sha256(key).hexdigest(): 'made up'}
        h = key.hex()
        words = [key[i:i + 4] for i in range(0, 16, 4)]
        for text in (h, h.upper(), f"x = bytes.fromhex('00{h}00')", '#' + h[:32] + 'abc',
                     '{ ' + ', '.join(f'0x{b:02X}' for b in key) + ' }',
                     '0x11, ' + ',\n    '.join(f'0x{b:02x}' for b in key),
                     ', '.join('0x' + w.hex() + 'u' for w in words),
                     ', '.join('0x' + w[::-1].hex() for w in words),
                     f'0x{h[:16]}ull, 0x{h[16:]}ull',
                     key.hex(' '), key.hex(':'), ''.join(f'\\x{b:02x}' for b in key),
                     base64.b64encode(key).decode()):
            self.assertEqual(find(text.encode(), keys), {'made up'}, text)
        self.assertEqual(find(b'\0\1\2' + key + b'\3', keys), {'made up'})     # in a binary file
        self.assertEqual(find(h[1:].encode() + b' ' + bytes(range(1, 9)), keys), set())


    def test_built_files_are_read_whole(self):
        # a key across the border of two pieces of a file is found too, and the answer says so
        key = bytes(range(200, 216))
        keys = {hashlib.sha256(key).hexdigest(): 'made up'}
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, 'lib.bin')
            with open(path, 'wb') as f:
                f.write(bytes(1000 - 7) + key + bytes(500))
            self.assertEqual(scan_piece((path, 0, 1000, keys))[1], {'made up'})
            self.assertEqual(scan_piece((path, 1000, 1000, keys))[1], set())
            with contextlib.redirect_stdout(io.StringIO()) as said:
                self.assertEqual(scan_built([folder], keys), 1)
                self.assertEqual(scan_built([folder], {}), 0)
                self.assertEqual(scan_built([os.path.join(folder, 'none')], keys), 1)   # nothing read isn't "no key"
            self.assertIn('made up', said.getvalue())

    def test_the_programs_table_has_the_same_hashes(self):
        # a wrong digit in runtime/install/player_key.cpp would refuse every player's right key
        with open(os.path.join(ROOT, 'runtime', 'install', 'player_key.cpp'), encoding='utf-8') as f:
            text = re.sub(r'#ifdef RECOMP_KEY_TEST.*?#else', '', f.read(), flags=re.S)
        table = text[text.index('constexpr PlayerKeyValue kWii[]'):text.index('constexpr PlayerKeyInfo kKeys[]')]
        found = [''.join(re.findall(r'0x([0-9a-f]{2})\b', m)) for m in re.findall(r'\{ "\w+", 16,\s*\{([^}]*)\}', table)]
        names = [KEYS.get(h) for h in found]
        self.assertEqual(names, ['Wii common key', 'Xbox 360 executable key'])
        self.assertEqual(found[1], next(iter(h for h, n in KEYS.items() if n == 'Xbox 360 executable key')))


if __name__ == '__main__':
    if len(sys.argv) > 2 and sys.argv[1] == '--built':
        sys.exit(scan_built(sys.argv[2:]))
    unittest.main()
