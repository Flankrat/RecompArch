# SPDX-License-Identifier: GPL-3.0-or-later
"""A made-up Wii U game (make_rpx.py) run from its start to its end: linked, recompiled, compiled, loaded by
runtime/cafe with the console's functions there, on three cores. Its threads count together behind a
mutex, it uses the console's memory heaps, reads a file, writes a save, loads a library of its own
while running, and says so with OSReport.

  python -m unittest discover -s tools/tests -p test_cafe_game.py -v
"""
import concurrent.futures
import glob
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
os.environ.setdefault('RECOMP_GAME', 'brawl')
import cafe_recomp                                      # noqa: E402
import make_rpx as m                                    # noqa: E402
import rpx                                              # noqa: E402
from cxx_compiler import find_cxx                       # noqa: E402

CXX = find_cxx()
ROOT = os.path.dirname(os.path.dirname(HERE))


class Assembler:
    """Writes a program: words, labels, calls of system functions, addresses of its data and code."""

    def __init__(self, program=True):
        self.file, self.program = m.Rpx(program), program
        self.words, self.labels, self.fixes, self.jumps = [], {}, [], []
        self.bytes, self.places = bytearray(), {}

    def code(self, *words):
        self.words += words

    def label(self, name):
        self.labels[name] = 4 * len(self.words)

    def jump(self, make, label):
        """A branch inside the program: make(distance)."""
        self.jumps.append((len(self.words), make, label))
        self.words.append(0)

    def call(self, name, library='coreinit'):
        self.fixes.append((4 * len(self.words), m.REL24, (library, name)))
        self.words.append(m.bl())

    def data(self, name, content, align=4):
        self.bytes += b'\0' * (-len(self.bytes) % align)
        self.places[name] = len(self.bytes)
        self.bytes += content.encode() + b'\0' if isinstance(content, str) else content

    def address(self, register, name, offset=0):
        """register = the address of a data item or a label."""
        self.fixes += [(4 * len(self.words) + 2, m.HA, (name, offset)), (4 * len(self.words) + 6, m.LO, (name, offset))]
        self.words += [m.lis(register, 0), m.addi(register, register, 0)]

    def system_data(self, register, name):
        self.fixes += [(4 * len(self.words) + 2, m.HA, ('data', 'coreinit', name)), (4 * len(self.words) + 6, m.LO, ('data', 'coreinit', name))]
        self.words += [m.lis(register, 0), m.lwz(register, 0, register)]

    def build(self, exports=()):
        for at, make, label in self.jumps:
            self.words[at] = make(self.labels[label] - 4 * at)
        text = self.file.text(self.words)
        data = self.file.data(bytes(self.bytes) or b'\0' * 4)
        code_symbol, data_symbol = self.file.symbol('', m.TEXT, text), self.file.symbol('', m.DATA, data)
        functions = sorted({w for _, kind, w in self.fixes if kind == m.REL24})
        libraries = {library: [n for l, n in functions if l == library] for library, _ in functions}
        imported = {(library, name): symbol for library, names in libraries.items()
                    for name, symbol in zip(names, self.file.imports(library, names))}
        items = sorted({w[2] for *_, w in self.fixes if w[0] == 'data'})
        if items:
            imported.update(zip((('data', 'coreinit', n) for n in items), self.file.imports('coreinit', items, functions=False)))
        for at, kind, what in self.fixes:
            if what in imported:
                self.file.relocate(text, at, imported[what], kind)
            elif what[0] in self.places:
                self.file.relocate(text, at, data_symbol, kind, self.places[what[0]] + what[1])
            else:
                self.file.relocate(text, at, code_symbol, kind, self.labels[what[0]] + what[1])
        if exports:
            self.file.exports({name: (text, m.TEXT + self.labels[name]) for name in exports})
        return self.file.build()

    # -- the usual frame of a function that calls others --
    def enter(self, label, *saved):
        self.label(label)
        self.saved = saved
        self.code(m.stwu(1, -64, 1), m.mflr(0), m.stw(0, 68, 1), *(m.stw(r, 16 + 4 * k, 1) for k, r in enumerate(saved)))

    def leave(self):
        self.code(*(m.lwz(r, 16 + 4 * k, 1) for k, r in enumerate(self.saved)), m.lwz(0, 68, 1), m.mtlr(0), m.addi(1, 1, 64), m.BLR)


THREADS, TIMES = 6, 500


def game_file():
    a = Assembler()
    a.data('hello', 'hello from %s with %d arguments, %5.2f and %08x\n')
    a.data('counted', 'counted %d\n')
    a.data('heap', 'heap: %d bytes at a multiple of 256: %d\n')
    a.data('late', 'content/late.rpl')
    a.data('late_name', 'Answer')
    a.data('answer', 'the late library says %d\n')
    a.data('missing', 'no such library: %d\n')
    a.data('half', b'\x40\x09\x21\xFB\x54\x44\x2D\x18', 8)
    a.data('made_says', 'interpreted: %d\n')
    # adds 1 to the word at r4, r3 times, as a lock would
    a.data('made', b''.join(w.to_bytes(4, 'big') for w in (
        m.lwarx(5, 0, 4), m.addi(5, 5, 1), m.stwcx_(5, 0, 4), m.bne(-12), m.addic_(3, 3, -1), m.bne(-20),
        m.SYNC, m.ISYNC, m.lwz(3, 0, 4), m.BLR)))
    a.data('counter', b'\0' * 4)
    a.data('mutex', b'\0' * 0x2C)
    a.data('handle', b'\0' * 8)
    a.data('threads', b'\0' * 0x6A0 * THREADS, 8)
    a.data('stacks', b'\0' * 0x1000 * THREADS, 8)

    # the thread that counts: TIMES times one more, with a read and a write far apart
    a.enter('worker', 31, 30)
    a.code(m.li(31, TIMES))
    a.label('worker_loop')
    a.address(3, 'mutex')
    a.call('OSLockMutex')
    a.address(30, 'counter')
    a.code(m.lwz(4, 0, 30), m.li(5, 20), m.mtctr(5))
    a.label('worker_wait')
    a.jump(m.bdnz, 'worker_wait')
    a.code(m.addi(4, 4, 1), m.stw(4, 0, 30))
    a.address(3, 'mutex')
    a.call('OSUnlockMutex')
    a.code(m.addic_(31, 31, -1))
    a.jump(m.bne, 'worker_loop')
    a.code(m.li(3, 0))
    a.leave()

    a.enter('main', 31, 30, 29, 28)
    a.code(m.mr(5, 3), m.lwz(4, 0, 4))
    a.address(3, 'half')
    a.code(m.lfd(1, 0, 3), m.lis(6, 0x1234), 0x4CC63242)          # (crset 6: a float follows)
    a.address(3, 'hello')
    a.call('OSReport')
    # memory from the default heap, through the pointer a game may replace
    a.system_data(12, 'MEMAllocFromDefaultHeapEx')
    a.code(m.li(3, 1000), m.li(4, 256), m.mtctr(12), m.BCTRL, m.mr(31, 3))
    a.code(m.slwi(5, 31, 24), m.li(4, 1000))                      # (its last 8 bits)
    a.address(3, 'heap')
    a.call('OSReport')
    a.system_data(12, 'MEMFreeToDefaultHeap')
    a.code(m.mr(3, 31), m.mtctr(12), m.BCTRL)
    # threads on all cores
    a.address(3, 'mutex')
    a.call('OSInitMutex')
    a.code(m.li(31, 0))
    a.address(30, 'threads')
    a.address(29, 'stacks', 0x1000)
    a.label('make')
    a.code(m.mr(3, 30), m.mr(5, 31), m.li(6, 0), m.mr(7, 29), m.li(8, 0x1000), m.li(9, 16), m.li(10, 7))
    a.address(4, 'worker')
    a.call('OSCreateThread')
    a.code(m.mr(3, 30))
    a.call('OSResumeThread')
    a.code(m.addi(30, 30, 0x6A0), m.addi(29, 29, 0x1000), m.addi(31, 31, 1), m.cmpwi(31, THREADS))
    a.jump(m.bne, 'make')
    a.address(30, 'threads')
    a.code(m.li(31, THREADS))
    a.label('join')
    a.code(m.mr(3, 30), m.li(4, 0))
    a.call('OSJoinThread')
    a.code(m.addi(30, 30, 0x6A0), m.addic_(31, 31, -1))
    a.jump(m.bne, 'join')
    a.address(4, 'counter')
    a.code(m.lwz(4, 0, 4))
    a.address(3, 'counted')
    a.call('OSReport')
    # code that nobody recompiled: some it has in its data, and the middle of a function
    a.address(12, 'made')
    a.code(m.mtctr(12), m.li(3, 100))
    a.address(4, 'handle')
    a.code(m.BCTRL, m.mr(4, 3))
    a.address(3, 'made_says')
    a.call('OSReport')
    a.address(12, 'function')
    a.code(m.addi(12, 12, 4), m.mtctr(12), m.li(3, 5), m.BCTRL, m.mr(4, 3))
    a.address(3, 'made_says')
    a.call('OSReport')
    # a library of its own, loaded only now; and one that isn't there
    a.address(3, 'late')
    a.address(4, 'handle')
    a.call('OSDynLoad_Acquire')
    a.address(3, 'handle')
    a.code(m.lwz(3, 0, 3), m.li(4, 0))
    a.address(5, 'late_name')
    a.address(6, 'handle', 4)
    a.call('OSDynLoad_FindExport')
    a.address(12, 'handle', 4)
    a.code(m.lwz(12, 0, 12), m.mtctr(12), m.BCTRL, m.mr(4, 3))
    a.address(3, 'answer')
    a.call('OSReport')
    a.address(3, 'late_name')
    a.address(4, 'handle')
    a.call('OSDynLoad_Acquire')
    a.address(4, 'handle')
    a.code(m.lwz(4, 0, 4))
    a.address(3, 'missing')
    a.call('OSReport')
    a.code(m.li(3, 7))
    a.call('exit')
    a.leave()
    a.label('function')
    a.code(m.li(3, 1), m.addi(3, 3, 10), m.BLR)
    a.file.entry = m.TEXT + a.labels['main']
    return a.build()


def late_file():
    """rpl_entry(handle, reason) sets a word; Answer() returns it."""
    a = Assembler(program=False)
    a.data('value', b'\0' * 4)
    a.label('rpl_entry')
    a.address(5, 'value')
    a.code(m.addi(4, 4, 41), m.stw(4, 0, 5), m.li(3, 0), m.BLR)
    a.label('Answer')
    a.address(3, 'value')
    a.code(m.lwz(3, 0, 3), m.BLR)
    return a.build(exports=['Answer'])


EXPECTED = f'''[OSConsole] hello from game.rpx with 1 arguments,  3.14 and 12340000
[OSConsole] heap: 1000 bytes at a multiple of 256: 0
[OSConsole] counted {THREADS * TIMES}
[OSConsole] interpreted: 100
[OSConsole] interpreted: 15
[OSConsole] the late library says 42
[OSConsole] no such library: 0
end: the game left with 7
'''


@unittest.skipUnless(CXX, 'no C++ compiler on PATH')
class GameTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.folder.cleanup)
        here = cls.folder.name
        linked = rpx.link(*rpx.load_order(rpx.Module(game_file(), 'game.rpx'), [rpx.Module(late_file(), 'late.rpl')]))
        assert not linked.problems and not linked.missing, linked.problems
        for name, text in cafe_recomp.generate(cafe_recomp.CafeProgram(linked)).items():
            with open(os.path.join(here, name), 'w', encoding='utf-8') as out:
                out.write(text)
        cls.image = os.path.join(here, 'cafe_image.bin')
        with open(cls.image, 'wb') as out:
            out.write(cafe_recomp.image(linked))
        cls.program = os.path.join(here, 'game.exe')
        windows = os.name == 'nt'
        runtime = os.path.join(ROOT, 'runtime')
        sources = [*glob.glob(os.path.join(here, '*.cpp')), *glob.glob(os.path.join(ROOT, 'tools', 'cafe_run', '*.cpp')),
                   *glob.glob(os.path.join(runtime, 'cpu', 'interp', '*.cpp')),
                   *glob.glob(os.path.join(runtime, 'cafe', '**', '*.cpp'), recursive=True),
                   os.path.join(runtime, 'platform', 'win32' if windows else 'linux', 'fiber.cpp')]
        system = ['-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN', '-D_CRT_SECURE_NO_WARNINGS'] if windows else \
            ['-pthread', '-include', os.path.join(runtime, 'platform', 'compat.h')]
        flags = ['-std=c++20', '-O1', '-w', '-DCAFE_CHECKS', *system, '-include', os.path.join(runtime, 'cpu', 'host_fma.h'), '-I', runtime, '-I', os.path.join(runtime, 'cpu'), '-I', here]
        objects = [os.path.join(here, f'{k}.o') for k in range(len(sources))]

        def compile_one(source, compiled):
            subprocess.run([*CXX, *flags, '-c', source, '-o', compiled], check=True)
        with concurrent.futures.ThreadPoolExecutor(max(2, (os.cpu_count() or 2) // 2)) as pool:
            list(pool.map(compile_one, sources, objects))
        subprocess.run([*CXX, *(['-pthread'] if not windows else []), '-o', cls.program, *objects], check=True)

    def run_game(self, *options):
        done = subprocess.run([self.program, self.image, *options], capture_output=True, text=True, timeout=120)
        text, _, decisions = done.stdout.partition('decisions: ')
        lines = text.splitlines(True)
        interpreted = [line for line in lines if 'was not recompiled' in line]
        self.assertEqual(len(interpreted), 2, text)       # (each address is named once)
        return done.returncode, ''.join(line for line in lines if line not in interpreted), decisions

    def test_taking_turns(self):
        first = self.run_game()
        self.assertEqual(first[:2], (0, EXPECTED))
        self.assertEqual(self.run_game(), first)                    # the same way twice
        other = self.run_game('--seed=5')
        self.assertEqual(other[:2], (0, EXPECTED))
        self.assertNotEqual(other[2], first[2])

    def test_side_by_side(self):
        self.assertEqual(self.run_game('--parallel')[:2], (0, EXPECTED))

    def test_damaged_image(self):
        with open(self.image, 'rb') as f:
            good = f.read()
        bad = os.path.join(self.folder.name, 'bad.bin')
        for data in (b'', good[:-5], b'XXXX' + good[4:]):
            with open(bad, 'wb') as f:
                f.write(data)
            done = subprocess.run([self.program, bad], capture_output=True, text=True, timeout=60)
            self.assertEqual(done.returncode, 1)
            self.assertIn('build the game again', done.stdout)


if __name__ == '__main__':
    unittest.main()
