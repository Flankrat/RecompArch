# SPDX-License-Identifier: GPL-3.0-or-later
"""The running PSP (families/psp) with three programs of ours (psp/console_programs.c): one saves all the time and is stopped or killed at many
moments, one changes its own code, one reads and writes files beside itself and on a disc. The console needs PPSSPP's source and a long build, so this is only run where one is named:

  RECOMP_PSP_PARTS=FOLDER python -m unittest test_psp_console       (from tools/tests)

FOLDER: a build of families/psp (psp_play, psp_family_play, recomparch_psp) with PPSSPP's compat.ini in console_files/psp beside it. Without
the name, build/psp of this source tree is used if it is there (families/psp/CMakeLists.txt says how to make it).
RECOMP_PSP_LLVM: the clang that compiles the programs' code as a player's PC does (default: the one tools/build_rom_code.py finds).

The programs are kept in psp/console_programs.zip, made with
  python tools/tests/test_psp_console.py --make      (needs a clang with MIPS support and ld.lld)
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import zipfile
import zlib
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.dirname(HERE)]
from test_psp_vfpu import CXX                                               # noqa: E402
from test_mips_programs import linker                                       # noqa: E402
from test_psp_programs import FOR_PSP, LAYOUT, as_prx                       # noqa: E402
from test_psp_recompile import package                                      # noqa: E402
from psp import prx                                                         # noqa: E402

KEPT = os.path.join(HERE, 'psp', 'console_programs.zip')
SOURCE = os.path.join(HERE, 'psp', 'console_programs.c')
EXE, LIB = ('.exe', '.dll') if os.name == 'nt' else ('', '.so')
PARTS = os.environ.get('RECOMP_PSP_PARTS', '')
OWN = os.path.join(os.path.dirname(os.path.dirname(HERE)), 'build', 'psp')
if not PARTS and os.path.isfile(os.path.join(OWN, 'psp_family_play' + EXE)):
    PARTS = OWN


def make():
    if not CXX or not linker():
        sys.exit('no clang and ld.lld')
    with tempfile.TemporaryDirectory() as tmp, zipfile.ZipFile(KEPT, 'w', zipfile.ZIP_DEFLATED) as z:
        path = os.path.join(tmp, 'x')
        with open(path + '.ld', 'w') as f:
            f.write(LAYOUT)
        for name in ('SAVES', 'CHANGES', 'FILES'):
            for command in ([*CXX, '-x', 'c', *FOR_PSP, '-O2', '-D' + name, SOURCE, '-o', path + '.o'],
                            [linker(), '-T', path + '.ld', '--emit-relocs', '-e', 'start', path + '.o', '-o', path]):
                subprocess.run(command, check=True)
            z.writestr(zipfile.ZipInfo(name.lower(), (2026, 12, 24, 0, 0, 0)), as_prx(path), zipfile.ZIP_DEFLATED)
    print(KEPT, os.path.getsize(KEPT), 'bytes')


def umd(files, system='PSP GAME'):
    """A disc's image (ISO 9660): files: {'PSP_GAME/SYSDIR/EBOOT.BIN': bytes}."""
    def both(v):
        return struct.pack('<I', v) + struct.pack('>I', v)

    def record(name, sector, size, folder):
        r = both(sector) + both(size) + bytes(7) + bytes([2 if folder else 0, 0, 0]) + b'\1\0\0\1' + bytes([len(name)]) + name
        r = b'\0' + r + bytes(len(r) + 2 & 1)
        return bytes([len(r) + 1]) + r
    tree = {}
    for path, data in files.items():
        at = tree
        *folders, name = path.split('/')
        for part in folders:
            at = at.setdefault(part, {})
        at[name] = data
    folders, todo = [], [tree]                          # (every folder has one sector, in this order from 20 on)
    while todo:
        folders.append(todo.pop(0))
        todo += [v for v in folders[-1].values() if isinstance(v, dict)]
    where = {id(f): 20 + n for n, f in enumerate(folders)}
    body, at = b'', 20 + len(folders)
    lists = []
    for f in folders:
        text = record(b'\0', where[id(f)], 2048, True) + record(b'\1', 20, 2048, True)
        for name, v in sorted(f.items()):
            if isinstance(v, dict):
                text += record(name.encode(), where[id(v)], 2048, True)
            else:
                text += record(name.encode() + b';1', at + len(body) // 2048, len(v), False)
                body += v + bytes(-len(v) % 2048)
        lists.append(text.ljust(2048, b'\0'))
    head = b'\1CD001\1\0' + system.encode().ljust(32) + b'OWN TEST'.ljust(32) + bytes(8) + both(at + len(body) // 2048) + bytes(32) + b'\1\0\0\1' * 2 + b'\0\x08\x08\0'
    head = head.ljust(156, b'\0') + record(b'\0', 20, 2048, True)
    return bytes(16 * 2048) + head.ljust(2048, b'\0') + (b'\xFFCD001\1').ljust(2048, b'\0') + bytes(2 * 2048) + b''.join(lists) + body


def cso(iso):
    """The same as a packed image."""
    parts, at = [], 24 + 4 * (len(iso) // 2048 + 1)
    index = []
    for n in range(0, len(iso), 2048):
        c = zlib.compressobj(9, zlib.DEFLATED, -15)
        packed = c.compress(iso[n:n + 2048]) + c.flush()
        plain = len(packed) >= 2048
        parts.append(iso[n:n + 2048] if plain else packed)
        index.append(at | plain << 31)
        at += len(parts[-1])
    return struct.pack('<4sIQIBBH', b'CISO', 24, len(iso), 2048, 1, 0, 0) + struct.pack(f'<{len(index) + 1}I', *index, at) + b''.join(parts)


def chd(iso):
    """The same as a CHD of a DVD (version 5), its blocks as they are."""
    iso += bytes(-len(iso) % 4096)
    start = 4096 * ((124 + len(iso) // 4096 * 4 + 4095) // 4096)                # (the list of blocks, then the blocks)
    head = struct.pack('>8sII4I3QII', b'MComprHD', 124, 5, 0, 0, 0, 0, len(iso), 124, 0, 4096, 2048) + bytes(60)
    return (head + struct.pack(f'>{len(iso) // 4096}I', *range(start // 4096, (start + len(iso)) // 4096))).ljust(start, b'\0') + iso


def chd_of_a_cd(iso):
    """What chdman's createcd makes of an .iso, unpacked: frames of 2448 bytes with a sector's 2048 at the start, and a list of tracks."""
    frame, block = 2448, 2448 * 8
    count = len(iso) // 2048
    data = b''.join(iso[n * 2048:n * 2048 + 2048].ljust(frame, b'\0') for n in range(count))
    data += bytes(-len(data) % block)
    blocks = len(data) // block
    start = -(-(124 + blocks * 4) // block)
    text = f'TRACK:1 TYPE:MODE1 SUBTYPE:NONE FRAMES:{count} PREGAP:0 PGTYPE:MODE1 PGSUB:RW POSTGAP:0'.encode() + b'\0'
    head = struct.pack('>8sII4I3QII', b'MComprHD', 124, 5, 0, 0, 0, 0, len(data), 124, start * block + len(data), block, frame) + bytes(60)
    return ((head + struct.pack(f'>{blocks}I', *range(start, start + blocks))).ljust(start * block, b'\0') + data +
            b'CHT2' + struct.pack('>IQ', 0x01000000 | len(text), 0) + text)


def picture_of(colour):
    """psp_play's checksum of a picture that has this colour everywhere."""
    h = 0xCBF29CE484222325
    for b in colour.to_bytes(4, 'little') * (480 * 272):
        h = (h ^ b) * 0x100000001B3 & 0xFFFFFFFFFFFFFFFF
    return f'{h:016x}'


def kept():
    with zipfile.ZipFile(KEPT) as z:
        return {n: z.read(n) for n in z.namelist()}


class Kept(unittest.TestCase):
    def test_programs(self):
        for name, data in kept().items():
            with self.subTest(name=name):
                m = prx.load(data)
                self.assertEqual((m.problems, m.name, len(m.imports)), ([], name, 16))


@unittest.skipUnless(PARTS, 'RECOMP_PSP_PARTS names no build of families/psp')
class Console(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = tempfile.mkdtemp(prefix='psp_console_')
        cls.addClassCleanup(shutil.rmtree, cls.work, ignore_errors=True)
        cls.code = {}
        for name, data in kept().items():
            program = os.path.join(cls.work, name + '.prx')
            with open(program, 'wb') as f:
                f.write(data)
            cls.code[name] = os.path.join(cls.work, name + LIB)
            llvm = os.environ.get('RECOMP_PSP_LLVM')
            subprocess.run([sys.executable, os.path.join(os.path.dirname(HERE), 'psp', 'recompile.py'), '--out', cls.code[name],
                            '--work', os.path.join(cls.work, name + '.build'), *(['--llvm', llvm] if llvm else []), program], check=True, capture_output=True)

    def play(self, name, frames, *more, seconds=60):
        stick = tempfile.mkdtemp(dir=self.work)
        command = [os.path.join(PARTS, 'psp_play' + EXE), os.path.join(self.work, name + '.prx'), stick,
                   os.path.join(PARTS, 'console_files', 'psp'), str(frames), *more]
        try:
            r = subprocess.run(command, capture_output=True, text=True, timeout=seconds)
        except subprocess.TimeoutExpired:
            self.fail(f'{name} {more}: it hangs')
        return r.returncode, r.stdout

    def test_a_program_that_changes_its_own_code(self):
        # "interpret" follows the compiled code's marks and hung with it: the measure is the console without any library
        for how in ((), ('code=' + self.code['changes'],), ('code=' + self.code['changes'], 'interpret')):
            with self.subTest(how=how):
                code, text = self.play('changes', 120, *how)
                self.assertEqual(code, 0, text)
                self.assertIn('last ' + picture_of(0x00FF00), text)

    # ---- a program's own folder, and discs
    def folder_run(self, program, stick, *more):
        r = subprocess.run([os.path.join(PARTS, 'psp_play' + EXE), program, stick, os.path.join(PARTS, 'console_files', 'psp'), '60', *more],
                           capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout)
        return re.search('last ([0-9a-f]{16})', r.stdout).group(1)

    def tree(self, folder):
        out = {}
        for d, _, names in os.walk(folder):
            for n in names:
                with open(os.path.join(d, n), 'rb') as f:
                    out[os.path.relpath(os.path.join(d, n), folder).replace(os.sep, '/')] = f.read()
        return out

    def test_a_folder_with_its_data(self):
        """The game finds its files in its folder on the stick; the install stays as it was; what it wrote is there at the next start."""
        game, stick = tempfile.mkdtemp(dir=self.work), tempfile.mkdtemp(dir=self.work)
        os.mkdir(os.path.join(game, 'Data'))            # (a PSP doesn't tell large letters from small ones)
        for name, data in (('EBOOT.PBP', package(kept()['files'])), ('Data/word.txt', b'own'), ('Data/change.txt', b'old'),
                           ('Data/gone.txt', b'old')):
            with open(os.path.join(game, name), 'wb') as f:
                f.write(data)
        before = self.tree(game)
        for start in (1, 2):
            self.assertEqual(self.folder_run(os.path.join(game, 'EBOOT.PBP'), stick, 'folder=My Game', 'whole', 'code=' + self.code['files']), picture_of(0x00FF00 | start))
        self.assertEqual(self.tree(game), before)
        wrote = {k.lower(): v for k, v in self.tree(stick).items() if 'my game' in k.lower()}
        self.assertEqual(wrote, {'psp/game/my game/data/change.txt': b'new', 'psp/game/my game/score.txt': b'2'})

    def test_two_names_of_one_folder(self):
        """The game was installed again from another folder: a program with that name written into it finds its save and its data there, too."""
        game, stick = tempfile.mkdtemp(dir=self.work), tempfile.mkdtemp(dir=self.work)
        for name, data in (('EBOOT.PBP', package(kept()['files'])), ('save.dat', b'new')):
            with open(os.path.join(game, name), 'wb') as f:
                f.write(data)
        found = os.path.join(stick, 'PSP', 'GAME', 'library', 'found.dat')
        self.folder_run(os.path.join(game, 'EBOOT.PBP'), stick, 'folder=library', 'also=OwnGame', 'whole')      # (the install's file)
        with open(found, 'rb') as f:
            self.assertEqual(f.read(), b'new')
        with open(os.path.join(os.path.dirname(found), 'save.dat'), 'wb') as f:
            f.write(b'old')
        self.folder_run(os.path.join(game, 'EBOOT.PBP'), stick, 'folder=library', 'also=OwnGame', 'whole')      # (what the game wrote)
        with open(found, 'rb') as f:
            self.assertEqual(f.read(), b'old')
        self.assertEqual(os.listdir(os.path.join(stick, 'PSP', 'GAME')), ['library'])

    def test_a_disc(self):
        iso = umd({'PSP_GAME/SYSDIR/EBOOT.BIN': kept()['files'], 'PSP_GAME/USRDIR/word.txt': b'own', 'UMD_DATA.BIN': b'OWNT-00001|'})
        for name, data in (('a.iso', iso), ('a.cso', cso(iso)), ('a.chd', chd(iso)), ('cd.chd', chd_of_a_cd(iso))):
            with self.subTest(name=name):
                path = os.path.join(self.work, name)
                with open(path, 'wb') as f:
                    f.write(data)
                self.assertEqual(self.folder_run(path, tempfile.mkdtemp(dir=self.work), 'code=' + self.code['files']), picture_of(0x00FF00))

    def test_a_packed_disc_with_short_sectors(self):
        """A damaged .chd isn't read behind its end: it is refused."""
        packed = chd(umd({'PSP_GAME/SYSDIR/EBOOT.BIN': kept()['files']}))
        path = os.path.join(self.work, 'short.chd')
        with open(path, 'wb') as f:
            f.write(packed[:60] + struct.pack('>I', 512) + packed[64:])
        r = subprocess.run([os.path.join(PARTS, 'psp_play' + EXE), path, tempfile.mkdtemp(dir=self.work), os.path.join(PARTS, 'console_files', 'psp'), '10', 'log'],
                           capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 1, r.stdout)
        self.assertIn('too short for a PSP disc', r.stdout + r.stderr)

    def test_the_folder_on_the_stick(self):
        """Installed again from a folder of another name, a game keeps what it wrote. A folder that the program made under a name of its own is
        never renamed: up to v0.1.64 a game had no folder from RecompArch and no note about one, and its saves lie there. The program reads them."""
        install = tempfile.mkdtemp(dir=self.work)
        shutil.copy(os.path.join(self.work, 'files.prx'), os.path.join(install, 'rom.bin'))
        os.mkdir(os.path.join(install, 'disc'))
        games = os.path.join(install, 'memory_stick', 'PSP', 'GAME')

        def put(name, text):
            path = os.path.join(games, *name.split('/'))
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, 'wb') as f:
                f.write(text)

        def start(name):
            with open(os.path.join(install, 'disc', 'source_image.txt'), 'w', encoding='utf-8') as f:
                f.write('C:\\Games\\' + name + '\\EBOOT.PBP\n')
            found = os.path.join(games, 'OwnGame', 'found.dat')
            r = subprocess.run(self.family(install, '', 0.1, 'until=' + found), capture_output=True, text=True, timeout=150)
            self.assertEqual(r.returncode, 0, r.stdout)
            with open(found, 'rb') as f:
                self.assertEqual(f.read(), b'old')
            os.remove(found)
            return self.tree(games), sorted(os.listdir(games))

        put('OwnGame/save.dat', b'old')
        put('../SAVEDATA/OWN00001/DATA.BIN', b'by the system')
        self.assertEqual(start('library'), ({'OwnGame/save.dat': b'old'}, ['OwnGame', 'library']))
        put('library/score.txt', b'7')
        put('library/sub/a.txt', b'a')
        self.assertEqual(start('new name'), ({'OwnGame/save.dat': b'old', 'library/score.txt': b'7', 'library/sub/a.txt': b'a'}, ['OwnGame', 'library']))
        # the program's own folder has that name: what isn't there yet is added, nothing is written over
        put('library/save.dat', b'other')
        put('OwnGame/sub/b.txt', b'b')
        self.assertEqual(start('OwnGame'), ({'OwnGame/save.dat': b'old', 'OwnGame/score.txt': b'7', 'OwnGame/sub/a.txt': b'a', 'OwnGame/sub/b.txt': b'b',
                                             'library/save.dat': b'other'}, ['OwnGame', 'library']))
        # and it stays where it is when the game comes from another folder after that
        self.assertEqual(start('new name')[1], ['OwnGame', 'library'])
        # a note that leads elsewhere isn't followed
        put('../SYSTEM/RECOMPARCH_FOLDER', b'../../..\n')
        self.assertEqual(start('last')[1], ['OwnGame', 'last', 'library'])
        self.assertEqual(self.tree(os.path.join(games, '..', 'SAVEDATA')), {'OWN00001/DATA.BIN': b'by the system'})

    # ---- files that a game writes itself
    THREE = ('often_a.dat', 'often_b.dat', 'often_c.dat')

    def folder(self):
        f = tempfile.mkdtemp(dir=self.work)
        shutil.copy(os.path.join(self.work, 'saves.prx'), os.path.join(f, 'rom.bin'))
        return f

    def files(self, folder):
        """What each of the three files is: the number of its round, None (not there), or what is wrong with it."""
        out = []
        for name in self.THREE:
            path = os.path.join(folder, 'memory_stick', name)
            if not os.path.exists(path):
                out.append(None)
                continue
            with open(path, 'rb') as f:
                data = f.read()
            out.append(data[0] if len(data) == 65536 and len(set(data)) == 1 else f'{name}: {len(data)} bytes, {len(set(data))} rounds')
        return out

    def family(self, folder, code, seconds, *more):
        return [os.path.join(PARTS, 'psp_family_play' + EXE), os.path.join(PARTS, ('' if os.name == 'nt' else 'lib') + 'recomparch_psp' + LIB),
                folder, code, f'{seconds:.3f}', *more]

    # ---- the other ways to save (often_a.dat alone; round 251 is the save from before)
    def run_until(self, folder, code, how, later, changes=1, names=('often_a.dat',)):
        """Plays and stops or kills it, `later` seconds after each of these files has got its place in this run (`changes`: so many times).
        What was wrong, or ''. Not after a fixed time: on a busy PC the program may not have got anywhere by then. The first change is the
        first round, whole; in mode k the second one is with records. (Before that a stop rightly brings the first round back there: what was
        written so far may be half a save.) Seen from outside by the files' times only, so nothing is held open."""
        paths = [os.path.join(folder, 'memory_stick', name) for name in names]
        last, seen = [self.look(path) for path in paths], [0] * len(paths)
        go = os.path.join(folder, 'go')
        if os.path.exists(go):
            os.remove(go)
        p = subprocess.Popen(self.family(folder, code, later if how == 'stop' else 60, 'until=' + go), stdout=subprocess.PIPE, text=True)
        end = time.monotonic() + 120
        while min(seen) < changes and time.monotonic() < end and p.poll() is None:
            for i, path in enumerate(paths):
                now = self.look(path)
                if now and now != last[i]:
                    last[i], seen[i] = now, seen[i] + 1
            time.sleep(0.005)
        if how == 'stop':
            with open(go, 'w'):
                pass
        else:
            time.sleep(later)
            p.kill()
        said = p.communicate(timeout=120)[0]
        if min(seen) < changes:
            return f'the files did not get their place while the program ran: {said}'
        return f'exit code {p.returncode}: {said}' if how == 'stop' and p.returncode else ''

    def look(self, path):
        try:
            s = os.stat(path)
        except OSError:
            return None
        return s.st_ino, s.st_mtime_ns, s.st_size

    def one_way(self, mode, code, how, times, first, step):
        """Runs one after another on one memory stick, each stopped or killed a little later. What was wrong, and what the file was.
        `first`: seconds after the first round is in its place (mode k: the records)."""
        folder = self.folder()
        stick = os.path.join(folder, 'memory_stick')
        os.mkdir(stick)
        with open(os.path.join(stick, 'mode'), 'w') as f:
            f.write(mode)
        wrong, found = [], []
        for n in range(times):
            began = os.path.join(stick, 'began')
            if os.path.exists(began):
                os.remove(began)
            path = os.path.join(stick, 'often_a.dat')
            if said := self.run_until(folder, code, how, first + n * step, 2 if mode == 'k' else 1):
                wrong.append(f'{n}: {said}')
            data = b''
            if os.path.exists(path):
                with open(path, 'rb') as f:
                    data = f.read()
            rounds, records = set(data), data.rstrip(bytes([251]))
            if len(data) == 65536 and len(rounds) == 1:
                found.append(data[0])
            # (longer than the old one: at Stop the console runs as fast as it can)
            elif mode == 'k' and len(data) >= 65536 and len(records) % 64 == 0 and records == b''.join(bytes([i % 250 + 1]) * 64 for i in range(len(records) // 64)):
                found.append('records')
            else:
                wrong.append(f'{n}: {len(data)} bytes, {len(rounds)} rounds')
                continue
            if mode == 'o' and os.path.exists(began) and found[-1] != 1:
                wrong.append(f'{n}: the save that was being written is lost')
        return wrong, found

    def all_ways(self, *runs):
        """Several at a time: they wait most of the time."""
        with ThreadPoolExecutor(5) as pool:
            jobs = [(run, pool.submit(self.one_way, *run)) for run in runs]
        out = {}
        for run, job in jobs:
            name = f'{run[0]} {"compiled" if run[1] else "interpreted"} {run[2]}'
            wrong, out[name] = job.result()
            with self.subTest(run=name):
                self.assertEqual(wrong, [])
        return out

    def test_other_ways_to_save(self):
        """Deleted and written anew, written beside and renamed, changed in place: whole after every stop and every kill."""
        self.all_ways(*((mode, code, how, 24, 0, 0.043) for mode in 'dri' for code in (self.code['saves'], '') for how in ('stop', 'kill')))

    def test_a_file_that_stays_open(self):
        """Every few seconds what was written so far is in its place, and once more when the player stops the game."""
        code = self.code['saves']
        found = self.all_ways(*(('k', code, 'stop', 6, first, 0.043) for first in (0, 0.3)), ('k', '', 'stop', 12, 0, 0.043),
                              *(('k', code, 'kill', 6, first, 0.043) for first in (0, 0.3)), ('k', '', 'kill', 12, 0, 0.043))
        for name, all_of_them in found.items():
            self.assertEqual(set(all_of_them), {'records'}, name)

    def test_a_save_that_never_ends(self):
        """Begun empty over a longer one and never closed: the older one stays."""
        found = self.all_ways(*(('e', self.code['saves'], how, 12, 0.5, 0.6) for how in ('stop', 'kill')))
        for name, all_of_them in found.items():
            self.assertEqual(set(all_of_them), {251}, name)

    def test_the_last_save_is_finished(self):
        """The game has begun to save when it is stopped: it gets the time for it, and start() waits as long."""
        found = self.all_ways(*(('o', code, 'stop', 12, 0.9, 0.09) for code in (self.code['saves'], '')))
        for name, all_of_them in found.items():
            self.assertIn(1, all_of_them, name)

    def test_stopped_while_it_saves(self):
        """The host ends the process as the program does: when the family's start returns, or its stop, whichever is first."""
        for code in (self.code['saves'], ''):
            folder = self.folder()
            for n in range(24):
                self.assertEqual(self.run_until(folder, code, 'stop', n * 0.043, names=self.THREE), '')
                self.assertEqual([x for x in self.files(folder) if not isinstance(x, int)], [], f'stop {n}, {"compiled" if code else "interpreted"}')

    def test_killed_while_it_saves(self):
        """The window's own close button and a crash end the process at once: the old file or the new one, whole."""
        folder, had = self.folder(), [None] * 3
        for n in range(24):
            self.assertEqual(self.run_until(folder, self.code['saves'], 'kill', n * 0.043, names=self.THREE), '')
            now = self.files(folder)
            self.assertEqual([x for x, was in zip(now, had) if isinstance(x, str) or (x is None and was is not None)], [], f'kill {n}')
            had = now
        self.assertNotIn(None, had)
        # and nothing of the cut ones is left after the next start
        subprocess.run(self.family(folder, self.code['saves'], 1), capture_output=True, timeout=60)
        self.assertEqual([f for _, _, names in os.walk(folder) for f in names if 'recomparch-' in f], [])


if __name__ == '__main__':
    if '--make' in sys.argv:
        make()
    else:
        unittest.main()
