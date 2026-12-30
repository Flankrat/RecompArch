#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Reads finished release packages whole and says whether one holds a known console key, or source code
of the build kit that decrypts or handles keys, or a folder of the computer it was built on, or lacks a
licence text (tools/package_texts.py). The packaging scripts run it on what they made; no package is
published before it passed.

  python tools/check_packages.py PACKAGE...      a package (zip, apk, tar.xz ...) or a folder
  python tools/check_packages.py --self-test     only tries itself on made-up packages

Every file is read, archives inside archives too (an APK's kit.zip and what is in that). Keys: the
SHA-256 list KEYS of tools/tests/test_no_console_keys.py. Only hashes are known here, so no key is
stored, read or printed. They are compared at every byte offset, whatever a file's size: 16 bytes as they
stand, with 2-, 4- and 8-byte words swapped, wholly reversed, and 20, 24 and 32 bytes; and with every
16 bytes written out as text (hex, number lists, \\x, base64: that test's candidates()).
Kit source: files below runtime/ and cores/ go through tools/stage_build_kit.py key_code().

Prints the file, the offset and the key's name, never a value. Exit code 0: nothing found. 1: found
something. 2: not everything could be read, so nothing is said about it.
A run starts with the self-test: made-up values packed in made-up archives must be found, and a package
without them must come out clean. The hashing is in tools/check_packages_sha.c, compiled at the start
with clang or gcc for a processor with SHA instructions; without either, Python does it (the same
answers, about fifty times slower).
"""
import argparse
import base64
import bz2
import contextlib
import gzip
import hashlib
import io
import lzma
import multiprocessing
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
sys.path.insert(0, os.path.join(TOOLS, 'tests'))
import build_game_dll  # noqa: E402
import package_texts  # noqa: E402
import stage_build_kit  # noqa: E402
import test_no_console_keys as known  # noqa: E402

DEPTH = 8   # archives inside archives
ARCHIVES = ('.zip', '.apk', '.jar', '.xz', '.gz', '.tar', '.tgz', '.bz2', '.zst', '.7z', '.lzma', '.rar')
# how a key's 16 bytes may stand in a file: name, and the size of the words that are swapped
FORMS = (('bytes', 1), ('2-byte words swapped', 2), ('4-byte words swapped', 4), ('8-byte words swapped', 8), ('reversed', 16))
LONGER = (20, 24, 32)
STEP = 1 << 16   # Python's own search: a file in pieces, for every processor
TEXT_STEP, TEXT_OVER = 4 << 20, 4096   # the search for text: pieces that overlap by more than a key written out
# our own source in a kit (not the toolkits beside it, cores/x360/sdk and cores/xbox/xboxrecomp)
KIT_SOURCE = re.compile(r'(?:^|[/!])((?:runtime|cores/x360/(?!sdk/)|cores/xbox/(?!xboxrecomp/))[^!]*\.(?:h|hpp|c|cc|cpp|inc|inl|in|py))$')


# a PlayStation BIOS, which only a player may have (runtime/install/player_bios.h): a file of its size that begins with a program for the
# console's processor, or a file with the line that names a system ROM in it, up to its number: RecompArch itself has the words
# without one, because it reads the line in the player's file
BIOS_SIZE, BIOS_LINE = 512 * 1024, re.compile(rb'System ROM Version \d\.\d')
BIOS_KINDS = {*range(17), 18, *range(32, 39), *range(40, 44), 46, *range(48, 52), 58}


CARD_SIZE = 256 * 1024
TURN = bytes(int(f'{v:08b}'[::-1], 2) for v in range(256))


def looks_like_system_card(path, size):
    """The player's own System Card of a PC Engine (player_bios.h SystemCard_Check): 256 KB, perhaps with 512 bytes in front, that begin
    with a table of jumps; American ones may have their bits the other way round."""
    if size not in (CARD_SIZE, CARD_SIZE + 512):
        return False
    with open(path, 'rb') as f:
        f.seek(size - CARD_SIZE)
        calls = f.read(48)[::3]
    return calls in (b'\x4c' * 16, (b'\x4c' * 16).translate(TURN))


def looks_like_bios(path, size):
    if size < BIOS_SIZE:
        return False
    with open(path, 'rb') as f:
        data = f.read()
    return bool(BIOS_LINE.search(data)) or size == BIOS_SIZE and any(data[:4]) and all(data[i + 3] >> 2 in BIOS_KINDS for i in range(0, 64, 4))


# a user's folder on Windows, Linux or a Mac, as plain or 16-bit text, also right behind other letters (-isystem/home/x, /mnt/c/Users/x), and the
# names that say nothing about who built the package: GitHub's machines, and examples in the texts of the tools it brings
FOLDER = re.compile(rb'(?:[A-Za-z]:[\\/]{1,2}Users|/(?:home|Users))[\\/]{1,2}([A-Za-z0-9][\w.-]*)')
FOLDER_WIDE = re.compile(rb'(?:[A-Za-z]\0:\0[\\/]\0U\0s\0e\0r\0s\0|/\0(?:h\0o\0m\0e|U\0s\0e\0r\0s)\0)[\\/]\0((?:[\w.-]\0)+)')
HOST = re.compile(rb'[A-Za-z0-9-]\.[a-z]{2,12}$')   # (in front of it: an address, example.org/home/x)
NOBODY = {b'runner', b'runneradmin', b'Public', b'user', b'bob', b'kingb', b'Galahad', b'MyUser',
          b'00000001'}   # (a PlayStation 3's first user, on every console: /dev_hdd0/home/00000001/savedata)


def user_folders(data):
    """The users whose folders are named in data."""
    found = {m.group(1) for m in FOLDER.finditer(data) if not HOST.search(data[max(0, m.start() - 16):m.start()])} | {m.group(1).replace(b'\0', b'') for m in FOLDER_WIDE.finditer(data)}
    return sorted(n.decode('latin-1') for n in found - NOBODY)


def blank(path):
    with open(path, 'rb') as f:
        return not f.read().strip()


class NotRead(Exception):
    """Something in a package couldn't be read: the check has no answer."""


def swap(data, size):
    return b''.join(data[i:i + size][::-1] for i in range(0, len(data), size))


def packed_files(data):
    """(name, bytes) of every file in an archive, or None when data isn't one. Raises when it is one that
    can't be read (damaged, with a password, of a kind this doesn't know)."""
    if data[:4] in (b'PK\3\4', b'PK\5\6'):
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            return [(i.filename, z.read(i)) for i in z.infolist() if not i.is_dir()]
    if data[:6] == b'7z\xbc\xaf\x27\x1c' or data[:3] == b']\0\0' and data[5:13] == b'\xff' * 8:
        raise ValueError('a 7z or lzma archive, which this check cannot open')
    whole = data
    for start, kind in ((b'\x1f\x8b\x08', gzip), (b'\xfd7zXZ\0', lzma), (b'BZh', bz2)):
        if data.startswith(start) and (kind is not bz2 or data[4:10] in (b'1AY&SY', b'\x17rE8P\x90')):
            whole = kind.decompress(data)
    if data[:4] == b'\x28\xb5\x2f\xfd':
        from compression import zstd   # (Python 3.14)
        whole = zstd.decompress(data)
    if whole[257:262] == b'ustar':
        with tarfile.open(fileobj=io.BytesIO(whole)) as t:
            return [(i.name, t.extractfile(i).read()) for i in t if i.isfile()]
    if whole is not data and not whole.strip(b'\0'):
        return []   # (a tar without files is only zeros)
    return None if whole is data else [('(unpacked)', whole)]


def unpack(name, data, out, listing, depth=0, package=False):
    """Writes data and everything packed in it to the folder out as numbered files. listing gets each
    one's name: package!file in it!file in that. package: data has to be an archive."""
    with open(os.path.join(out, str(len(listing))), 'wb') as f:
        f.write(data)
    listing.append(name)
    try:
        inside = packed_files(data)
    except Exception as e:   # (whatever a damaged archive or one with a password raises)
        raise NotRead(f'{name} could not be unpacked: {e}') from e
    if inside is None and (package or name.lower().endswith(ARCHIVES)):
        raise NotRead(f'{name} is not an archive this check can open')
    if inside is not None and not inside:
        raise NotRead(f'{name} is an archive without any files')
    if inside and depth >= DEPTH:
        raise NotRead(f'{name}: archives nested deeper than {DEPTH}')
    for n, d in inside or ():
        unpack(f'{name}!{n}', d, out, listing, depth + 1)


# ---- the search, in C or in Python: both give (file, number of the hash, offset, form)
def compile_scanner(folder):
    """tools/check_packages_sha.c as a program in folder, or None where it can't be built or run."""
    exe = os.path.join(folder, 'scan.exe' if os.name == 'nt' else 'scan')
    compilers = [shutil.which('clang'), shutil.which('gcc')]
    with contextlib.suppress(SystemExit):   # (the pinned LLVM, where neither is on the PATH)
        compilers.append(shutil.which('clang', path=build_game_dll.find_llvm(None)))
    for compiler in filter(None, compilers):
        r = subprocess.run([compiler, '-O3', '-msha', '-msse4.1', '-mssse3', '-D_CRT_SECURE_NO_WARNINGS',
                            os.path.join(TOOLS, 'check_packages_sha.c'), '-o', exe], capture_output=True)
        # (without files it only checks its own SHA-256, which a processor without the instructions can't)
        if r.returncode == 0 and subprocess.run([exe, '--check'], capture_output=True).returncode == 0:
            return exe
    return None


def look_c(job):
    exe, hashes, files = job
    r = subprocess.run([exe, hashes, *files], capture_output=True, text=True)
    if r.returncode:
        raise NotRead('the scanner failed: ' + r.stderr.strip())
    hits = [line.split(' ', 3) for line in r.stdout.splitlines()]
    return [(files[int(f)], int(k), int(at), form) for f, k, at, form in hits]


def look_python(job):
    path, start, keys = job
    with open(path, 'rb') as f:
        f.seek(start)
        data = f.read(STEP + max(LONGER) - 1)
    sha, hits = hashlib.sha256, []
    for i in range(min(STEP, len(data) - 15)):
        piece = data[i:i + 16]
        if piece.count(piece[:1]) == 16:
            continue   # (padding)
        tries = [(form, swap(piece, size) if size > 1 else piece) for form, size in FORMS]
        tries += [(f'{n} bytes', data[i:i + n]) for n in LONGER if i + n <= len(data)]
        for form, t in tries:
            k = keys.get(sha(t).digest())
            if k is not None:
                hits.append((path, k, start + i, form))
    return hits


def look_text(job):
    """The keys written out as text in a file, by their numbers, the users whose folders it names, and the libraries in it when it is a program."""
    path, start, keys = job
    with open(path, 'rb') as f:
        binary = f.read(4).startswith(package_texts.BINARY)
        f.seek(start)
        data = f.read(TEXT_STEP + TEXT_OVER)
    return path, sorted({keys[h] for h in (hashlib.sha256(c).digest() for c in set(known.candidates(data))) if h in keys}), user_folders(data), package_texts.inside(data) if binary else []


def check(sources, keys, exe, jobs, package=False):
    """sources: (name, bytes) pairs, each one an archive when package is set. Returns (what was found, number of files, number of bytes)."""
    with tempfile.TemporaryDirectory(prefix='check-packages-') as work:
        out, listing = os.path.join(work, 'files'), []
        os.makedirs(out)
        for name, data in sources:
            unpack(name, data, out, listing, package=package)
        paths = [os.path.join(out, str(i)) for i in range(len(listing))]
        name_of = dict(zip(paths, listing))
        sizes = {p: os.path.getsize(p) for p in paths}
        hashes, names = [bytes.fromhex(h) for h in keys], list(keys.values())
        number = {h: i for i, h in enumerate(hashes)}
        found = []
        for name, path in zip(listing, paths):
            if looks_like_bios(path, sizes[path]):
                found.append(f'BIOS: {name} looks like a PlayStation BIOS')
            if looks_like_system_card(path, sizes[path]):
                found.append(f'BIOS: {name} looks like a PC Engine System Card')
            m = KIT_SOURCE.search(name)
            if m:
                with open(path, encoding='utf-8', errors='replace') as f:
                    why = stage_build_kit.key_code(m.group(1), f.read())
                if why:
                    found.append(f'KEY CODE: {name} ({why})')
        with multiprocessing.Pool(jobs) as pool:
            if exe:
                table = os.path.join(work, 'hashes')
                with open(table, 'wb') as f:
                    f.write(b''.join(hashes))
                # the big ones first, each to the group with the least so far
                groups = [[0, []] for _ in range(max(1, min(len(paths), jobs * 4)))]
                for p in sorted(paths, key=sizes.get, reverse=True):
                    g = min(groups, key=lambda g: g[0])
                    g[0] += sizes[p]
                    g[1].append(p)
                results = pool.imap_unordered(look_c, [(exe, table, g[i:i + 100]) for _, g in groups for i in range(0, len(g), 100)])
            else:
                results = pool.imap_unordered(look_python, [(p, at, number) for p in paths for at in range(0, sizes[p], STEP)])
            for hits in results:
                found += [f'KEY {names[k]}: {name_of[p]} at offset {at:#x} ({form})' for p, k, at, form in hits]
            libraries = []
            for p, ks, users, held in pool.imap_unordered(look_text, [(p, at, number) for p in paths for at in range(0, max(sizes[p], 1), TEXT_STEP)], 8):
                found += [f'KEY {names[k]}: {name_of[p]}, written out as text' for k in ks]
                found += [f'FOLDER: {name_of[p]} names the folder of the user {u}' for u in users]
                libraries += [(library, name_of[p]) for library in held]
        empty = [name for name, path in zip(listing, paths) if sizes[path] < 4096 and blank(path)]
        found += [f'TEXT: {text} is missing' for text in package_texts.missing(listing, found=libraries, empty=empty)]
        return sorted(set(found)), len(listing), sum(sizes.values())


def folders_and_texts(top):
    """What the folder of a finished package has of users' folders and lacks of licence texts, without the search for keys (which takes
    hours without a processor with SHA instructions: tools/package_macos.py)."""
    found, names, libraries, empty = [], [], [], []
    for root, _, files in os.walk(top):
        for path in (os.path.join(root, f) for f in files):
            if os.path.islink(path):
                continue
            names.append(os.path.relpath(path, top).replace(os.sep, '/'))
            with open(path, 'rb') as f:
                data = f.read()
            empty += [] if data.strip() else [names[-1]]
            found += [f'FOLDER: {names[-1]} names the folder of the user {u}' for u in user_folders(data)]
            if data.startswith(package_texts.BINARY):
                libraries += [(library, names[-1]) for library in package_texts.inside(data)]
    return found + [f'TEXT: {text} is missing' for text in package_texts.missing(names, found=libraries, empty=empty)]


# ---- the self-test
def zipped(files, method=zipfile.ZIP_DEFLATED):
    b = io.BytesIO()
    with zipfile.ZipFile(b, 'w', method) as z:
        for name, data in files.items():
            z.writestr(name, data)
    return b.getvalue()


def tarred(files, mode='w:xz'):
    b = io.BytesIO()
    with tarfile.open(fileobj=b, mode=mode) as t:
        for name, data in files.items():
            i = tarfile.TarInfo(name)
            i.size = len(data)
            t.addfile(i, io.BytesIO(data))
    return b.getvalue()


def made_up(text, size=16):
    return hashlib.sha256(text.encode()).digest()[:size]


def noise(size, seed):
    return b'\0' + b''.join(made_up(f'{seed}{i}', 32) for i in range(size // 32 + 1))[:size]


def self_test_cases():
    """({name: package}, keys): each package holds one of the made-up keys, in a way of its own."""
    key, long = made_up('a made-up key of this check'), made_up('a longer made-up key', 32)
    keys = {hashlib.sha256(key).hexdigest(): 'made up', hashlib.sha256(long).hexdigest(): 'made up, 32 bytes'}
    # (over the border of two pieces of a file, at an odd offset)
    inside = lambda k: noise(STEP - 9, 'x') + k + noise(77, 'y')
    cases = {
        'a zip in a zip in a tar.xz': tarred({'a': zipped({'kit.zip': zipped({'lib.so': inside(key)})})}),
        'the last bytes of a file': zipped({'b': noise(999, 'z') + key}, zipfile.ZIP_LZMA),
        'a file packed with gzip alone': zipped({'c.gz': gzip.compress(inside(key))}),
        '32 bytes': zipped({'d': inside(long)}),
        'hex text': zipped({'e.py': b'x = "' + key.hex().upper().encode() + b'"'}),
        'a list of numbers': zipped({'f.h': ', '.join(f'0x{b:02x}' for b in key).encode()}),
        'base64': zipped({'g.txt': b' ' + base64.b64encode(key) + b' '}),
    }
    cases.update({form: zipped({'h': inside(swap(key, size))}) for form, size in FORMS})
    return cases, keys


def self_test(exe, jobs, say=print):
    # (all of them in one package and one search: starting a search takes the most time)
    cases, keys = self_test_cases()
    code = 'kit.zip!runtime/install/some_decrypt.cpp'
    packed = zipped({**cases, 'kit.zip': zipped({code.split('!')[1]: b'int x;'})})
    found = check([('test', packed)], keys, exe, jobs)[0]
    missed = [what for what in cases if not any(f.startswith('KEY made up') and f': test!{what}!' in f for f in found)]
    missed += [] if any(f.startswith(f'KEY CODE: test!{code}') for f in found) else ['source code that decrypts']
    folders = {'w': rb'x C:\Users\Made.Up\src\a.cpp', 'l': b'-I/home/made-up/src', 'i': b'-isystem/home/made-up/src', 'c': b'/mnt/c/Users/made-up/src', 'm': b'\0/Users/made_up/a', 'u': 'C:\\Users\\MadeUp\\a'.encode('utf-16-le')}
    named = check([('test', zipped({'f.zip': zipped({k: noise(999, k) + v for k, v in folders.items()}), 'RecompArch.exe': b'', 'lib.dll': b'MZ' + noise(999, 'v') + b'OpenSSL 3.0.1 14 Dec 2021'}))], keys, exe, jobs)[0]
    missed += [f'a user\'s folder: {k}' for k in folders if not any(f.startswith(f'FOLDER: test!f.zip!{k} ') for f in named)]
    missed += [] if 'TEXT: licenses/zlib-LICENSE.txt is missing' in named else ['a missing licence text']
    missed += [] if 'TEXT: the licence of OpenSSL, which is in test!lib.dll is missing' in named else ['a library within another']
    # (made up: sixteen times the same instruction, then nothing; and the line in the middle of a larger file)
    bios = b'\1\0\x08\x3c' * 16
    bios += bytes(BIOS_SIZE - len(bios))
    card = (b'\x4c\0\0' * 16 + noise(CARD_SIZE, 'o'))[:CARD_SIZE]
    images = check([('test', zipped({'d': card, 'e': bytes(512) + card.translate(TURN), 'a': bios, 'b': noise(BIOS_SIZE, 'm') + b'System ROM Version 1.0 ' + noise(99, 'n'), 'kit.zip': zipped({'c': bios})}))], keys, exe, jobs)[0]
    missed += [f'a BIOS image: {n}' for n in ('a', 'b', 'd', 'e', 'kit.zip!c') if not any(f.startswith('BIOS: ') and f'test!{n} ' in f for f in images)]
    for what in missed:
        say(f'self-test: NOT FOUND: {what}')
    wrong = check([('test', zipped({'i': noise(3000, 'q'), 'j': bytes(BIOS_SIZE), 'm': (b'\x4c\0\0' * 15 + noise(CARD_SIZE, 'p'))[:CARD_SIZE], 'k': noise(BIOS_SIZE - 1, 'k')[:BIOS_SIZE],
                                       'l': noise(BIOS_SIZE, 'l') + b'System ROM Version \0region' + noise(99, 'n'), 'runtime/cpu/ppc_context.h': b'int y;',
                                       'n': b'C:\\Users\\runneradmin\\a /home/runner/b https://example.org/home/page /home/ C:\\Users\\'}))], keys, exe, jobs)[0]
    if wrong:
        say(f'self-test: found in a package without anything: {wrong}')
    return not missed and not wrong


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('packages', nargs='*')
    ap.add_argument('--self-test', action='store_true')
    ap.add_argument('--python', action='store_true', help="don't use the C part")
    ap.add_argument('--jobs', type=int, default=max(1, min(8, os.cpu_count() or 1)))
    a = ap.parse_args(argv)
    if not a.packages and not a.self_test:
        ap.error('no package given')
    with tempfile.TemporaryDirectory(prefix='check-packages-') as work:
        exe = None if a.python else compile_scanner(work)
        try:
            if not self_test(exe, a.jobs):
                print('check_packages: the self-test FAILED: nothing was checked')
                return 2
            print(f'check_packages: self-test passed ({"C" if exe else "Python: slow"}); {len(known.KEYS)} known keys, by hash', flush=True)
            bad = False
            for p in a.packages:
                files = [p] if os.path.isfile(p) else sorted(os.path.join(r, f) for r, _, names in os.walk(p) for f in names)
                if not files:
                    raise NotRead(f'{p}: no files there')
                sources = []
                for f in files:
                    with open(f, 'rb') as h:
                        sources.append((os.path.basename(p) if f == p else os.path.relpath(f, p).replace('\\', '/'), h.read()))
                found, n, size = check(sources, known.KEYS, exe, a.jobs, files == [p])
                print(f'{os.path.basename(p)}: {n} files, {size / 1e6:.0f} MB read: ' + (f'{len(found)} FOUND' if found else 'no console key, no key code, no user folder, every licence text'))
                for f in found:
                    print('  ' + f)
                sys.stdout.flush()
                bad |= bool(found)
        except (NotRead, OSError) as e:
            print(f'check_packages: NOT CHECKED: {e}')
            return 2
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
