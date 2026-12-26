# SPDX-License-Identifier: GPL-3.0-or-later
"""A made-up Wii U game (make_rpx.py) run from its start to its end: linked, recompiled, compiled, loaded by
runtime/cafe with the console's functions there, on three cores. Its threads count together behind a
mutex, it uses the console's memory heaps, reads a file, writes a save, loads a library of its own
while running, and says so with OSReport.

  python -m unittest discover -s tools/tests -p test_cafe_game.py -v
"""
import atexit
import concurrent.futures
import functools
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
    a.jump(m.b, 'files')
    a.label('files_done')
    a.jump(m.b, 'others')
    a.label('others_done')
    a.code(m.li(3, 7))
    a.call('exit')
    a.leave()
    files(a)
    others(a)
    a.label('function')
    a.code(m.li(3, 1), m.addi(3, 3, 10), m.BLR)
    a.file.entry = m.TEXT + a.labels['main']
    return a.build()


# what the game opens, one after the other, and what the console answers
OPENS = [('/vol/content/Data/Hello.txt', 'r', 0), ('/vol/content/dATA/hello.TXT', 'rb', 0),
         ('/vol/content/data/../Data/./Hello.txt', 'r', 0), ('/vol/content/none.txt', 'r', -6),
         ('/vol/content/Data', 'r', -7), ('/vol/content/new.txt', 'w', -10), ('/vol/content/Data/Hello.txt', 'r+', -10),
         ('/vol/content/..\\outside.txt', 'r', -6), ('/vol/content/../outside.txt', 'r', -6),
         ('/vol/content/../../outside.txt', 'r', -6), ('/vol/content/Data/../../../outside.txt', 'r', -6),
         ('/vol/outside.txt', 'r', -6), ('/vol/save/new.txt', 'r', -6), ('/vol/save/none/new.txt', 'w', -6)]
WRITTEN = b'saved by a made-up game, in one go'
BIG = 300_000


def files(a):
    """The part of main that uses files: jumped to, and back to files_done."""
    a.data('client', b'\0' * 0x1700, 64)
    a.data('block', b'\0' * 0xA80, 64)
    a.data('buffer', b'\0' * (BIG + 64), 64)
    a.data('written', WRITTEN, 64)
    a.data('entry', b'\0' * 0x164, 64)
    a.data('file', b'\0' * 4)
    a.data('other file', b'\0' * 4)
    a.data('opened', 'open %d: %d\n')
    a.data('status', '%s: %d\n')
    a.data('read', 'read %d: %s\n')
    a.data('found', 'found %s, %d bytes, folder: %d\n')
    a.data('second', 'second word of the big file: %d\n')
    for name in ('r', 'rb', 'w', 'r+', 'a'):
        a.data('mode ' + name, name)
    for k, (path, *_) in enumerate(OPENS):
        a.data(f'path {k}', path)
    a.data('save', '/vol/save/Slot 1/game.sav')
    a.data('moved', '/vol/save/Slot 1/moved.sav')
    a.data('gone', '/vol/save/Slot 1/gone.sav')
    a.data('slot', '/vol/save/Slot 1')
    a.data('folder', '/vol/content/Data')
    a.data('big', 'big.bin')

    def call(name, *arguments):
        """name(client, block, ..., no errors handled): a text is an address, a tuple a value in memory."""
        a.address(3, 'client')
        a.address(4, 'block')
        for register, value in enumerate(arguments, 5):
            if isinstance(value, str):
                a.address(register, value)
            elif isinstance(value, tuple):
                a.address(register, value[0])
                a.code(m.lwz(register, 0, register))
            else:
                a.code(m.lis(register, value >> 16), m.ori(register, register, value & 0xFFFF))
        a.code(m.li(5 + len(arguments), 0))
        a.call(name)

    def say(label):
        a.data('says ' + label, label)
        a.code(m.mr(5, 3))
        a.address(3, 'status')
        a.address(4, 'says ' + label)
        a.call('OSReport')

    a.label('files')
    a.call('FSInit')
    a.address(3, 'client')
    a.code(m.li(4, 0))
    a.call('FSAddClient')
    a.address(3, 'block')
    a.call('FSInitCmdBlock')
    for k, (path, mode, answer) in enumerate(OPENS):
        call('FSOpenFile', f'path {k}', 'mode ' + mode, 'file')
        a.code(m.mr(5, 3), m.li(4, k))
        a.address(3, 'opened')
        a.call('OSReport')
        if not answer:
            call('FSReadFile', 'buffer', 1, 64, ('file',), 0)
            a.code(m.mr(4, 3))
            a.address(3, 'read')
            a.address(5, 'buffer')
            a.call('OSReport')
            call('FSCloseFile', ('file',))
    # a folder, in the order of the names
    call('FSOpenDir', 'folder', 'file')
    a.label('next entry')
    call('FSReadDir', ('file',), 'entry')
    a.code(m.cmpwi(3, 0))
    a.jump(m.bne, 'last entry')
    a.address(3, 'found')
    a.address(4, 'entry', 0x64)
    a.address(6, 'entry')
    a.code(m.lwz(5, 0x10, 6), m.lwz(6, 0, 6), m.srwi(6, 6, 31))
    a.call('OSReport')
    a.jump(m.b, 'next entry')
    a.label('last entry')
    say('end of the folder')
    call('FSCloseDir', ('file',))
    # a big file, by a name from the current folder
    call('FSChangeDir', 'folder')
    call('FSOpenFile', 'big', 'mode r', 'file')
    call('FSReadFile', 'buffer', 4, BIG // 4 + 10, ('file',), 0)
    say('words read')
    call('FSIsEof', ('file',))
    say('at the end')
    call('FSSetPosFile', ('file',), 4)
    call('FSReadFile', 'buffer', 4, 1, ('file',), 0)
    a.address(3, 'second')
    a.address(4, 'buffer')
    a.code(m.lwz(4, 0, 4))
    a.call('OSReport')
    call('FSCloseFile', ('file',))
    call('FSCloseFile', ('file',))
    say('closed twice')
    call('FSOpenFile', 'big', 'mode r', 'other file')
    call('FSCloseFile', ('file',))
    say('closed the next one by the old handle')
    call('FSCloseFile', ('other file',))
    # a save: written, more added, renamed, removed
    call('FSMakeDir', 'slot')
    say('folder made')
    call('FSMakeDir', 'slot')
    say('made again')
    call('FSOpenFile', 'save', 'mode w', 'file')
    call('FSWriteFile', 'written', 1, len(WRITTEN), ('file',), 0)
    say('written')
    call('FSCloseFile', ('file',))
    call('FSOpenFile', 'save', 'mode a', 'file')
    call('FSWriteFile', 'written', 1, 5, ('file',), 0)
    say('added')
    call('FSCloseFile', ('file',))
    call('FSRename', 'save', 'moved')
    say('renamed')
    call('FSOpenFile', 'gone', 'mode w', 'file')
    call('FSCloseFile', ('file',))
    call('FSRemove', 'gone')
    say('removed')
    call('FSRemove', 'gone')
    say('removed again')
    call('FSRemove', 'folder')
    say('removed a folder of the game')
    a.address(3, 'client')
    a.code(m.li(4, 0))
    a.call('FSDelClient')
    a.jump(m.b, 'files_done')


def others(a):
    """Coroutines, queues of tasks, the cores' own fast memory, code made while running."""
    a.data('main routine', b'\0' * 0x180, 8)
    a.data('routine', b'\0' * 0x180, 8)
    a.data('routine stack', b'\0' * 0x2000, 8)
    a.data('said', '%s: %d\n')
    a.data('tasks', b'\0' * 0x2C * 9, 8)
    a.data('task list', b'\0' * 4 * 9)
    a.data('queue', b'\0' * 0x50, 8)
    a.data('total', b'\0' * 4)
    a.data('helpers', b'\0' * 0x6A0 * 2, 8)
    a.data('helper stacks', b'\0' * 0x2000 * 2, 8)
    a.data('fast', bytes(range(64)), 32)
    a.data('from fast', b'\0' * 64, 32)
    a.data('made start', b'\0' * 8)
    a.data('made answer', b''.join(w.to_bytes(4, 'big') for w in (m.addi(3, 3, 1000), m.BLR)))

    def say(label):
        a.data('says ' + label, label)
        a.code(m.mr(5, 3))
        a.address(3, 'said')
        a.address(4, 'says ' + label)
        a.call('OSReport')

    def switch(source, target):
        a.address(3, source)
        a.address(4, target)
        a.call('OSSwitchCoroutine')

    # counts 1, 2, 3 ... in r29, which is its own, and gives each to the other side in 'total'
    a.label('routine code')
    a.code(m.li(29, 0))
    a.label('routine next')
    a.jump(m.bl, 'routine step')
    a.jump(m.b, 'routine next')
    a.enter('routine step')           # (switches from inside a call)
    a.address(4, 'total')
    a.code(m.addi(29, 29, 1), m.stw(29, 0, 4))
    switch('routine', 'main routine')
    a.leave()
    # a task: adds its number to 'total', which all cores do
    a.enter('task', 31)
    a.code(m.mr(31, 3))
    a.address(3, 'total')
    a.code(m.mr(4, 31))
    a.call('OSAddAtomic')
    a.code(m.mr(3, 31))
    a.leave()
    # a helper thread: does tasks until there are none
    a.enter('helper')
    a.address(3, 'queue')
    a.code(m.li(4, 1))
    a.call('MPRunTasksFromTaskQ')
    a.code(m.li(3, 0))
    a.leave()

    a.label('others')
    a.address(3, 'routine')
    a.address(4, 'routine code')
    a.address(5, 'routine stack', 0x1FF0)
    a.call('OSInitCoroutine')
    a.code(m.li(31, 5), m.li(30, 0), m.li(29, 77))
    a.label('switch again')
    switch('main routine', 'routine')
    a.address(4, 'total')
    a.code(m.lwz(4, 0, 4), m.add(30, 30, 4), m.addic_(31, 31, -1))
    a.jump(m.bne, 'switch again')
    a.code(m.mr(3, 30))
    say('sum of what the coroutine counted')
    a.code(m.mr(3, 29))
    say('its register here')
    # nine tasks for two helpers
    a.address(4, 'total')
    a.code(m.li(3, 0), m.stw(3, 0, 4))
    a.address(3, 'queue')
    a.address(4, 'task list')
    a.code(m.li(5, 9))
    a.call('MPInitTaskQ')
    a.address(30, 'tasks')
    a.code(m.li(31, 1))
    a.label('next task')
    a.code(m.mr(3, 30), m.mr(5, 31), m.li(6, 0))
    a.address(4, 'task')
    a.call('MPInitTask')
    a.address(3, 'queue')
    a.code(m.mr(4, 30))
    a.call('MPEnqueTask')
    a.code(m.addi(30, 30, 0x2C), m.addi(31, 31, 1), m.cmpwi(31, 10))
    a.jump(m.bne, 'next task')
    a.address(3, 'queue')
    a.call('MPStartTaskQ')
    for k, core in enumerate((1, 4)):
        a.address(3, 'helpers', 0x6A0 * k)
        a.address(4, 'helper')
        a.address(7, 'helper stacks', 0x2000 * (k + 1))
        a.code(m.li(5, 0), m.li(6, 0), m.li(8, 0x2000), m.li(9, 16), m.li(10, core))
        a.call('OSCreateThread')
        a.address(3, 'helpers', 0x6A0 * k)
        a.call('OSResumeThread')
    a.address(3, 'queue')
    a.code(m.li(4, 16))
    a.call('MPWaitTaskQ')
    a.address(3, 'total')
    a.code(m.lwz(3, 0, 3))
    say('sum of the tasks')
    for k in range(2):
        a.address(3, 'helpers', 0x6A0 * k)
        a.code(m.li(4, 0))
        a.call('OSJoinThread')
    # the core's fast memory: 0x300 bytes take two of its blocks of 0x200
    a.call('LCEnableDMA')
    a.code(m.li(3, 0x300))
    a.call('LCAlloc')
    a.code(m.mr(31, 3), m.mr(3, 31))
    a.address(4, 'fast')
    a.code(m.li(5, 2))
    a.call('LCLoadDMABlocks')
    a.address(3, 'from fast')
    a.code(m.mr(4, 31), m.li(5, 2))
    a.call('LCStoreDMABlocks')
    a.address(3, 'from fast')
    a.code(m.lwz(3, 60, 3))
    say('through the fast memory')
    a.call('LCGetUnallocated')
    say('left of it')
    a.code(m.mr(3, 31))
    a.call('LCDealloc')
    a.call('LCGetAllocatableSize')
    say('and after')
    a.call('LCDisableDMA')
    # code made now
    a.address(3, 'made start')
    a.address(4, 'made start', 4)
    a.call('OSGetCodegenVirtAddrRange')
    a.address(3, 'made start')
    a.code(m.lwz(3, 0, 3), m.mr(31, 3), m.li(5, 8))
    a.address(4, 'made answer')
    a.call('OSCodegenCopy')
    a.code(m.mtctr(31), m.li(3, 11), m.BCTRL)
    say('the code made now')
    jumps(a, say)
    a.jump(m.b, 'others_done')


def jumps(a, say):
    """setjmp and longjmp as a game's own C library has them: out of functions that are still open."""
    a.data('place', b'\0' * 16)
    a.data('place 2', b'\0' * 16)
    a.jump(m.b, 'jumps')
    a.label('setjmp')
    a.code(m.mflr(0), m.stw(0, 0, 3), m.stw(1, 4, 3), m.stw(31, 8, 3), m.stw(30, 12, 3), m.li(3, 0), m.BLR)
    a.label('longjmp')
    a.code(m.lwz(0, 0, 3), m.mtlr(0), m.lwz(1, 4, 3), m.lwz(31, 8, 3), m.lwz(30, 12, 3), m.mr(3, 4), m.BLR)
    # deeper(n, value): calls itself n times, then jumps to 'place'
    a.enter('deeper', 31, 30)
    a.code(m.mr(31, 3), m.li(30, 99), m.addic_(3, 3, -1))
    a.jump(m.bne, 'go deeper')
    a.address(3, 'place')
    a.jump(m.bl, 'longjmp')
    a.label('go deeper')
    a.jump(m.bl, 'deeper')
    a.code(m.li(3, -1))                       # (nobody comes back here)
    a.leave()
    # inner(value): a jump that ends in a function called by the one the next jump goes to
    a.enter('inner', 31)
    a.code(m.mr(31, 3))
    a.address(3, 'place 2')
    a.jump(m.bl, 'setjmp')
    a.code(m.cmpwi(3, 0))
    a.jump(m.bne, 'inner again')
    a.address(3, 'place 2')
    a.code(m.li(4, 5))
    a.jump(m.bl, 'longjmp')
    a.label('inner again')
    a.code(m.add(3, 3, 31))                   # 5 + value, returned the ordinary way
    a.leave()
    a.enter('outer', 31, 30)
    a.code(m.li(31, 0), m.li(30, 7))
    a.address(3, 'place')
    a.jump(m.bl, 'setjmp')
    a.code(m.add(31, 31, 3))
    a.address(4, 'jumps made')
    a.code(m.lwz(5, 0, 4), m.addi(5, 5, 1), m.stw(5, 0, 4), m.cmpwi(5, 4))
    a.jump(m.beq, 'jumped enough')
    a.code(m.addi(4, 3, 10), m.li(3, 6))
    a.jump(m.b, 'elsewhere')
    a.label('jumped enough')
    a.code(m.mr(3, 31))
    a.jump(m.bl, 'inner')
    a.code(m.add(3, 3, 30))                   # 30 (the last value: 31 is put back each time) + 5 + 7
    a.leave()
    a.data('jumps made', b'\0' * 4)
    a.label('elsewhere')                      # (a part of outer that a compiler moved away: outer's frame is open)
    a.jump(m.bl, 'deeper')
    a.jump(m.b, 'jumped enough')
    a.label('jumps')
    a.code(m.li(31, 1234))
    a.jump(m.bl, 'outer')
    say('after the jumps')
    a.code(m.mr(3, 31))
    say('a register of the caller')


OTHERS = f'''[OSConsole] sum of what the coroutine counted: 15
[OSConsole] its register here: 77
[OSConsole] sum of the tasks: 45
[OSConsole] through the fast memory: {0x3C3D3E3F}
[OSConsole] left of it: {0x4000 - 0x400}
[OSConsole] and after: {0x4000}
[OSConsole] the code made now: 1011
[OSConsole] after the jumps: 42
[OSConsole] a register of the caller: 1234
'''
HELLO = 'hello from the disc'
SAID = ''.join(f'[OSConsole] open {k}: {answer}\n' + ('' if answer else f'[OSConsole] read {len(HELLO)}: {HELLO}\n')
               for k, (_, _, answer) in enumerate(OPENS)) + f'''[OSConsole] found Hello.txt, {len(HELLO)} bytes, folder: 0
[OSConsole] found Zoo, 0 bytes, folder: 1
[OSConsole] found big.bin, {BIG} bytes, folder: 0
[OSConsole] end of the folder: -2
[OSConsole] words read: {BIG // 4}
[OSConsole] at the end: -2
[OSConsole] second word of the big file: 1
[OSConsole] closed twice: -1024
[OSConsole] closed the next one by the old handle: -1024
[OSConsole] folder made: 0
[OSConsole] made again: -5
[OSConsole] written: {len(WRITTEN)}
[OSConsole] added: 5
[OSConsole] renamed: 0
[OSConsole] removed: 0
[OSConsole] removed again: -6
[OSConsole] removed a folder of the game: -10
'''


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
{SAID}{OTHERS}end: the game left with 7
'''


# The compiler's flags for everything here. RECOMP_TEST_SANITIZE=undefined: with that check built in
# (its reports go to the error output, and make the tests fail)
SANITIZE = [f'-fsanitize={os.environ["RECOMP_TEST_SANITIZE"]}', '-fno-sanitize-recover=all', '-g'] \
    if os.environ.get('RECOMP_TEST_SANITIZE') else []
WINDOWS = os.name == 'nt'


def compile_all(sources, folder, *include, extra=()):
    """The sources compiled side by side: their object files."""
    runtime = os.path.join(ROOT, 'runtime')
    system = ['-DNOMINMAX', '-DWIN32_LEAN_AND_MEAN', '-D_CRT_SECURE_NO_WARNINGS'] if WINDOWS else \
        ['-pthread', '-include', os.path.join(runtime, 'platform', 'compat.h')]
    flags = ['-std=c++20', '-O1', '-w', '-DCAFE_CHECKS', '-DCAFE_NO_GRAPHICS', *SANITIZE, *extra, *system, '-include', os.path.join(runtime, 'cpu', 'host_fma.h'),
             '-I', runtime, '-I', os.path.join(runtime, 'cpu')]
    for path in include:
        flags += ['-I', path]
    objects = [os.path.join(folder, f'{k}.o') for k in range(len(sources))]

    def compile_one(source, compiled):
        subprocess.run([*CXX, *flags, '-c', source, '-o', compiled], check=True)
    with concurrent.futures.ThreadPoolExecutor(max(2, (os.cpu_count() or 2) // 2)) as pool:
        list(pool.map(compile_one, sources, objects))
    return objects


def system_sources():
    """The console's system without its graphics, which need Vulkan and glslang: runtime/cafe's files."""
    here = os.path.join(ROOT, 'runtime', 'cafe')
    return [f for f in glob.glob(os.path.join(here, '**', '*.cpp'), recursive=True)
            if os.path.relpath(f, here).split(os.sep)[0] not in ('cemu', 'cafe_graphics.cpp', 'cafe_vk_picture.cpp', 'cafe_shader_cache.cpp',
                                                                'cafe_surfaces.cpp', 'cafe_tiles.cpp', 'cafe_sound_libs.cpp', 'cafe_zlib.cpp')]


def platform_sources():
    """What the system needs of runtime/platform (as in cmake/cafe.cmake); LIBRARIES: what these link with."""
    return [os.path.join(ROOT, 'runtime', 'platform', *name.split('/')) for name in
            (('win32/fiber.cpp', 'win32/stack_reserve.cpp', 'win32/film_codec.cpp') if WINDOWS else ('linux/fiber.cpp', 'linux/film_codec.cpp'))]


LIBRARIES = ['-lole32', '-lmfuuid', '-lwmcodecdspuuid', '-lstrmiids'] if WINDOWS else ['-pthread', '-ldl']


@functools.lru_cache(None)
def runtime_objects():
    """The console's side, the same for every game: compiled once."""
    folder = tempfile.TemporaryDirectory()
    atexit.register(folder.cleanup)
    runtime = os.path.join(ROOT, 'runtime')
    return compile_all([*glob.glob(os.path.join(ROOT, 'tools', 'cafe_run', '*.cpp')),
                        *glob.glob(os.path.join(runtime, 'cpu', 'interp', '*.cpp')),
                        # (without the part that makes a library of it for the program)
                        *(f for f in system_sources() if os.path.basename(f) not in ('cafe_family.cpp', 'cafe_library.cpp')),
                        *platform_sources()], folder.name)


def build_game(folder, game, libraries=()):
    """Links, recompiles and compiles a game (its .rpx as bytes, its own libraries by name): (program, image)."""
    linked = rpx.link(*rpx.load_order(rpx.Module(game, 'game.rpx'), [rpx.Module(data, name) for name, data in libraries]))
    assert not linked.problems and not linked.missing, linked.problems
    for name, text in cafe_recomp.generate(cafe_recomp.CafeProgram(linked)).items():
        with open(os.path.join(folder, name), 'w', encoding='utf-8') as out:
            out.write(text)
    image = os.path.join(folder, 'cafe_image.bin')
    with open(image, 'wb') as out:
        out.write(cafe_recomp.image(linked))
    program = os.path.join(folder, 'game.exe')
    objects = compile_all(glob.glob(os.path.join(folder, '*.cpp')), folder, folder) + runtime_objects()
    subprocess.run([*CXX, *SANITIZE, '-o', program, *objects, *LIBRARIES], check=True)
    return program, image


@unittest.skipUnless(CXX, 'no C++ compiler on PATH')
class GameTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.folder.cleanup)
        here = cls.folder.name
        cls.content = os.path.join(here, 'disc', 'content')
        os.makedirs(os.path.join(cls.content, 'Data', 'Zoo'))
        for name, content in (('Data/Hello.txt', HELLO.encode()), ('Data/big.bin', b''.join(k.to_bytes(4, 'big') for k in range(BIG // 4))),
                              ('../outside.txt', b'not for the game'), ('../../outside.txt', b'nor this')):
            with open(os.path.join(cls.content, name), 'wb') as out:
                out.write(content)
        cls.program, cls.image = build_game(here, game_file(), [('late.rpl', late_file())])

    def run_game(self, *options):
        with tempfile.TemporaryDirectory(dir=self.folder.name) as folder:
            save = os.path.join(folder, 'not there yet')
            done = subprocess.run([self.program, self.image, f'--content={self.content}', f'--save={save}', *options],
                                  capture_output=True, text=True, timeout=120)
            left = [os.path.relpath(p, save).replace(os.sep, '/') for p in glob.glob(os.path.join(save, '**', '*.*'), recursive=True)]
            self.assertEqual(left, ['Slot 1/moved.sav'], done.stdout)
            with open(os.path.join(save, left[0]), 'rb') as f:
                self.assertEqual(f.read(), WRITTEN + WRITTEN[:5])
        text, _, decisions = done.stdout.partition('decisions: ')
        lines = text.splitlines(True)
        interpreted = [line for line in lines if 'was not recompiled' in line]
        self.assertEqual(len(interpreted), 3, text)       # (each address is named once)
        return done.returncode, ''.join(line for line in lines if line not in interpreted and 'a jump out of open' not in line), decisions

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
        changed = [good[:at] + bytes([good[at] ^ 0x10]) + good[at + 1:] for at in range(0, len(good), len(good) // 40)]
        for data in (b'', b'RCIM', good[:-5], good + b'\0', b'XXXX' + good[4:], *changed):
            with open(bad, 'wb') as f:
                f.write(data)
            done = subprocess.run([self.program, bad], capture_output=True, text=True, timeout=60)
            self.assertEqual(done.returncode, 1)
            self.assertIn('build the game again', done.stdout)


if __name__ == '__main__':
    unittest.main()
