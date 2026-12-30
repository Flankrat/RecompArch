# SPDX-License-Identifier: GPL-3.0-or-later
"""A second made-up Wii U game, for the corners of the system's functions: every value it prints was
worked out by hand from what the function is said to do. Coroutines that spoil each other's registers,
queues of tasks used in every order, the cores' fast memory in pieces, code written over and run again,
and files: names a PC reads differently, and a save opened when no more files can be open.

  python -m unittest discover -s tools/tests -p test_cafe_game_calls.py -v
"""
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
import make_rpx as m                                    # noqa: E402
import test_cafe_game as game                           # noqa: E402

FAST = 0xFFC40000 - (1 << 32)          # where the fast memory begins, as a register shows it
MOST_HANDLES = 960
SAVED = b'a save that has to stay'


class Program(game.Assembler):
    """The game being written, and what it is expected to say."""

    def __init__(self):
        super().__init__()
        self.expected = []
        self.data('line', '%s: %d\n')

    def show(self, label, want):
        """Prints r3."""
        self.data('says ' + label, label)
        self.code(m.mr(5, 3))
        self.address(3, 'line')
        self.address(4, 'says ' + label)
        self.call('OSReport')
        self.expected.append(f'[OSConsole] {label}: {want}\n')

    def give(self, name, *arguments):
        """Calls name(...): a text is an address, (text, offset) one behind it, a number itself."""
        for register, value in enumerate(arguments, 3):
            if isinstance(value, str):
                self.address(register, value)
            elif isinstance(value, tuple):
                self.address(register, *value)
            else:
                self.number(register, value)
        self.call(name)

    def number(self, register, value):
        if -0x8000 <= value < 0x8000:
            self.code(m.li(register, value))
        else:
            self.code(m.lis(register, value >> 16 & 0xFFFF), m.ori(register, register, value & 0xFFFF))

    def word(self, name, offset=0):
        """r3 = a word of the game's memory."""
        self.address(3, name)
        self.code(m.lwz(3, offset, 3))

    def word_at(self, register, name):
        """register = a word of the game's memory."""
        self.address(register, name)
        self.code(m.lwz(register, 0, register))

    def distance(self, name, offset=0):
        """r3 = r3 - an address."""
        self.address(4, name, offset)
        self.code(m.subf(3, 4, 3))


def coroutines(a):
    for name in ('main routine', 'routine A', 'routine B'):
        a.data(name, b'\0' * 0x180, 8)
    for name in ('stack A', 'stack B', 'stack C'):
        a.data(name, b'\0' * 0x2000, 16)
    a.data('trace', b'\0' * 4)
    a.data('pi', b'\x40\x09\x21\xFB\x54\x44\x2D\x18', 8)
    a.data('two', b'\x40\0\0\0\0\0\0\0', 8)
    a.data('a float', b'\0' * 8, 8)

    def trace(digit):              # trace = trace * 10 + digit
        a.address(6, 'trace')
        a.code(m.lwz(7, 0, 6), m.slwi(8, 7, 3), m.slwi(9, 7, 1), m.add(7, 8, 9), m.addi(7, 7, digit), m.stw(7, 0, 6))

    def switch(source, target):
        a.give('OSSwitchCoroutine', source, target)

    def begin():
        a.give('OSInitCoroutine', 'routine A', 'code A', ('stack A', 0x1FF0))
        a.give('OSInitCoroutine', 'routine B', 'code B', ('stack B', 0x1FF0))

    # A and B pass control straight to each other; each spoils every kept register it can
    a.label('code A')
    a.address(20, 'two')
    a.code(m.lfd(14, 0, 20), m.lfd(31, 0, 20), m.li(14, 111), m.li(31, 222), m.li(29, 1), m.cmpwi(29, 5))
    trace(1)
    switch('routine A', 'routine B')
    a.code(m.cmpwi(14, 111))
    a.jump(m.bne, 'A lost')
    trace(3)
    a.code(m.cmpwi(14, 5))   # (not equal, as the main routine's last one was: else the check there can't fail)
    switch('routine A', 'main routine')
    a.label('A lost')
    trace(9)
    switch('routine A', 'main routine')
    a.jump(m.b, 'A lost')
    a.label('code B')
    a.code(m.li(14, 333), m.li(31, 444), m.li(30, 6))
    trace(2)
    switch('routine B', 'routine A')
    trace(4)
    switch('routine B', 'main routine')
    trace(9)
    switch('routine B', 'main routine')
    a.enter('add four')
    a.code(m.add(3, 3, 4), m.add(3, 3, 5), m.add(3, 3, 6))
    a.leave()

    a.label('coroutines')
    begin()
    a.address(20, 'pi')
    a.code(m.lfd(14, 0, 20), m.lfd(31, 0, 20), m.li(14, 7), m.li(31, 8), m.li(30, 9), m.li(29, 10), m.cmpwi(29, 10))
    switch('main routine', 'routine A')
    a.jump(m.bne, 'condition lost')
    a.code(m.li(28, 1))
    a.jump(m.b, 'condition known')
    a.label('condition lost')
    a.code(m.li(28, 0))
    a.label('condition known')
    a.address(6, 'a float')
    a.code(m.stfd(14, 0, 6), m.add(27, 14, 31), m.add(27, 27, 30), m.add(27, 27, 29))
    a.word('trace')
    a.show('order', 123)
    a.code(m.mr(3, 28))
    a.show('condition register kept', 1)
    a.code(m.mr(3, 27))
    a.show('registers 14, 29, 30 and 31', 7 + 8 + 9 + 10)
    a.word('a float')
    a.show('f14', 0x400921FB)
    a.address(6, 'a float')
    a.code(m.stfd(31, 0, 6))
    a.word('a float', 4)
    a.show('f31', 0x54442D18)
    switch('main routine', 'routine B')
    a.word('trace')
    a.show('order with B again', 1234)
    a.address(3, 'trace')
    a.code(m.li(4, 0), m.stw(4, 0, 3))
    begin()                        # (both anew, though they were in the middle of something)
    switch('main routine', 'routine A')
    a.word('trace')
    a.show('order when begun anew', 123)
    a.code(m.mr(26, 1))
    a.give('OSSwitchFiberEx', 1, 20, 300, 4000, 'add four', ('stack C', 0x1FF0))
    a.show('a call on another stack', 4321)
    a.code(m.subf(3, 26, 1))
    a.show('the stack moved by', 0)
    a.jump(m.b, 'coroutines done')


def tasks(a):
    TASK, STATE, DONE = 0x2C, 4, 0x18           # a task's size; places in a queue
    a.data('sum', b'\0' * 4)
    a.data('queue', b'\0' * 0x50, 8)
    a.data('queue list', b'\0' * 4 * 6)
    a.data('tasks', b'\0' * TASK * 6, 8)
    a.data('info', b'\0' * 0x20, 8)
    a.data('some', b'\xEE' * 16)
    a.enter('task', 31)
    a.code(m.mr(31, 3), m.mr(4, 3))
    a.address(3, 'sum')
    a.call('OSAddAtomic')
    a.code(m.addi(3, 31, 100))
    a.leave()

    a.label('tasks begin')
    a.give('MPInitTaskQ', 'queue', 'queue list', 5)
    for k in range(6):
        a.give('MPInitTask', ('tasks', TASK * k), 'task', k + 1, 0)
        a.give('MPEnqueTask', 'queue', ('tasks', TASK * k))
        a.show(f'task {k} taken', int(k < 5))   # (room for five)
    a.give('MPEnqueTask', 'queue', 'tasks')
    a.show('the first one again', 0)
    a.give('MPDequeTask', 'queue')
    a.show('taken out before the start', 0)
    a.give('MPStartTaskQ', 'queue')
    a.show('started', 1)
    a.give('MPStartTaskQ', 'queue')
    a.show('started twice', 0)
    a.give('MPDequeTask', 'queue')
    a.code(m.mr(31, 3))
    a.distance('tasks')
    a.show('the first task out', 0)
    a.code(m.mr(3, 31))
    a.call('MPRunTask')
    a.show('run by hand', 1)
    a.code(m.mr(3, 31))
    a.call('MPRunTask')
    a.show('run again', 0)
    a.word('tasks', 0x18)
    a.show('its result', 101)
    a.word('tasks', 0x1C)
    a.show('its core', 1)
    a.code(m.li(5, 0), m.lis(6, 0x10), m.li(4, 16))
    a.address(3, 'queue')
    a.call('MPWaitTaskQWithTimeout')
    a.show('waited for the end in vain', 0)
    a.give('MPGetTaskQInfo', 'queue', 'info')
    for offset, name, want in ((0, 'state', 2), (4, 'tasks', 5), (8, 'ready', 4), (12, 'running', 0), (16, 'done', 1)):
        a.word('info', offset)
        a.show('info: ' + name, want)
    a.give('MPRunTasksFromTaskQ', 'queue', 3)
    a.word('sum')
    a.show('sum of all tasks', 15)
    a.word('queue', STATE)
    a.show('state at the end', 16)
    a.word('queue', DONE)
    a.show('done', 5)
    a.give('MPWaitTaskQWithTimeout', 'queue', 16, 0, 1000)
    a.show('waited for the end', 1)
    a.give('MPResetTaskQ', 'queue')
    a.show('reset', 1)
    a.give('MPStartTaskQ', 'queue')
    # several at once: a list of the game's own 4-byte addresses, and nothing behind it touched
    a.give('MPDequeTasks', 'queue', 'some', 2)
    a.show('two out at once', 2)
    for k in range(2):
        a.word('some', 4 * k)
        a.code(m.mr(31, 3))
        a.distance('tasks', TASK * k)
        a.show(f'number {k} of the two', 0)
    for k in (2, 3):
        a.word('some', 4 * k)
        a.show(f'word {k} behind the list', 0xEEEEEEEE - (1 << 32))
    a.give('MPStopTaskQ', 'queue')
    a.show('stopped', 1)
    a.word('queue', STATE)
    a.show('state when stopped', 8)
    a.code(m.mr(3, 31))
    a.call('MPRunTask')
    a.show('run after the stop', 0)
    a.give('MPTermTaskQ', 'queue')
    a.jump(m.b, 'tasks done')


def fast_memory(a):
    pattern = bytes(k * 7 & 255 for k in range(0x1000))
    a.data('source', pattern, 32)
    a.data('target', b'\0' * 0x1000, 32)

    def alloc(size, label, want):
        a.give('LCAlloc', size)
        a.show(label, want)

    def free(offset):
        a.give('LCDealloc', FAST + offset)

    def ask(name, label, want):
        a.call(name)
        a.show(label, want)

    a.label('fast memory')
    a.call('LCEnableDMA')
    ask('LCIsDMAEnabled', 'fast memory on', 1)
    alloc(0, 'nothing asked for', 0)
    alloc(0x4001, 'too much asked for', 0)
    alloc(0x201, 'first piece', FAST)              # (blocks of 0x200)
    alloc(0x200, 'second piece', FAST + 0x400)
    alloc(0x3A00, 'the rest', FAST + 0x600)
    alloc(1, 'one more', 0)
    ask('LCGetUnallocated', 'left', 0)
    free(0x200)
    ask('LCGetUnallocated', 'left after giving back from the middle of one', 0)
    free(0)
    ask('LCGetUnallocated', 'left after giving back the first', 0x400)
    alloc(0x600, 'too long for the gap', 0)
    alloc(0x400, 'fits the gap', FAST)
    free(0)
    free(0x600)
    ask('LCGetAllocatableSize', 'largest gap', 0x3A00)
    ask('LCGetUnallocated', 'all gaps', 0x3E00)
    a.give('LCLoadDMABlocks', FAST, 'source', 0)   # (0 blocks: 128 of them)
    a.give('LCStoreDMABlocks', 'target', FAST, 0)
    a.word('target', 0xFFC)
    a.show('the last word of 128 blocks', int.from_bytes(pattern[-4:], 'big', signed=True))
    free(0x400)
    ask('LCGetUnallocated', 'everything given back', 0x4000)
    a.call('LCDisableDMA')
    ask('LCIsDMAEnabled', 'fast memory off', 0)
    a.jump(m.b, 'fast memory done')


def made_code(a):
    a.data('room', b'\0' * 8)
    for name, add in (('adds 5', 5), ('adds 9', 9)):
        a.data(name, b''.join(w.to_bytes(4, 'big') for w in (m.addi(3, 3, add), m.BLR)))
    a.label('made code')
    a.give('OSGetCodegenVirtAddrRange', 'room', ('room', 4))
    a.word('room')
    a.code(m.mr(31, 3))
    a.word('room', 4)
    a.code(m.add(30, 31, 3))
    a.show('room for made code', 0x1000000)
    for name, add in (('adds 5', 5), ('adds 9', 9)):          # (the second is written over the first)
        for place, where, value in (('begin', m.mr(12, 31), 10), ('end', m.addi(12, 30, -8), 20)):
            a.code(where, m.mr(3, 12), m.li(5, 8))
            a.address(4, name)
            a.call('OSCodegenCopy')
            a.code(where, m.mtctr(12), m.li(3, value), m.BCTRL)
            a.show(f'{name}, at the {place} of the room', value + add)
    a.jump(m.b, 'made code done')


def jumps(a):
    """What longjmp and a C++ exception do: LR and r1 as they were further out, and a return. From a function that
    was called through a pointer (a callback, a virtual function), with one and with three calls open."""
    a.data('kept', b'\0' * 8)
    a.enter('thrower')
    a.address(4, 'kept')
    a.code(m.lwz(0, 0, 4), m.mtlr(0), m.lwz(1, 4, 4), m.addi(3, 3, 1), m.BLR)
    a.enter('by pointer')
    a.address(12, 'thrower')
    a.code(m.mtctr(12), m.addi(3, 3, 10), m.BCTRL, m.li(3, -1))
    a.leave()
    a.enter('deep')
    a.jump(m.bl, 'by pointer')
    a.code(m.li(3, -2))
    a.leave()
    a.label('jumps')
    for value, function in ((100, 'thrower'), (200, 'by pointer'), (300, 'deep')):
        a.address(4, 'kept')
        a.address(5, 'landed from ' + function)
        a.code(m.stw(5, 0, 4), m.stw(1, 4, 4))
        a.address(12, function)
        a.code(m.li(31, value + 7), m.mtctr(12), m.li(3, value), m.BCTRL, m.li(3, -3))
        a.jump(m.b, 'after ' + function)
        a.label('landed from ' + function)
        a.code(m.addi(3, 3, 1000))
        a.label('after ' + function)
        a.show('a jump out of ' + function, value + 1001 + (0 if function == 'thrower' else 10))
        a.code(m.mr(3, 31))
        a.show('and its register', value + 7)
    a.jump(m.b, 'jumps done')


# names a PC might take for something else, and one that isn't UTF-8 (Shift-JIS): Windows can't have
# them, so the game is told "not found" there; elsewhere they are names like any other, but a Mac's disk
# refuses the one that isn't UTF-8
ODD = ['nul', 'folder/nul', 'aux.sav', 'COM1', '...', ' ', 'folder/.. ', 'same.', 'same ', b'\x83\x65\x83\x58\x83\x67']
NO_NAMES = ODD if game.WINDOWS else ODD[-1:] if sys.platform == 'darwin' else []


def files(a):
    a.data('client', b'\0' * 0x1700, 64)
    a.data('block', b'\0' * 0xA80, 64)
    a.data('buffer', b'\0' * 64, 64)
    a.data('saved', SAVED, 64)
    a.data('handles', b'\0' * 4 * (MOST_HANDLES + 1))
    a.data('file', b'\0' * 4)
    for mode in 'rw':
        a.data('mode ' + mode, mode)
    for name in ('folder', 'empty', 'empty/...', 'same', 'full.sav', 'new.sav', 'cut.sav'):
        a.data('at ' + name, '/vol/save/' + name)
    a.data('content', '/vol/content/a.txt')
    a.data('all saves', '/vol/save/.')
    a.data('on the card', '/vol/external01/moved')
    a.data('the card', '/vol/external01')
    a.data('cut on the card', '/vol/external01/cut.sav')
    for k, name in enumerate(ODD):
        a.data(f'odd {k}', b'/vol/save/' + (name if isinstance(name, bytes) else name.encode()) + b'\0')

    def call(name, *arguments):
        """name(client, block, ..., no errors handled). '*x': the word at x."""
        a.address(3, 'client')
        a.address(4, 'block')
        for register, value in enumerate(arguments, 5):
            if isinstance(value, int):
                a.number(register, value)
            elif value[0] == '*':
                a.address(register, value[1:])
                a.code(m.lwz(register, 0, register))
            else:
                a.address(register, value)
        a.code(m.li(5 + len(arguments), 0))
        a.call(name)

    a.label('files')
    a.call('FSInit')
    a.give('FSAddClient', 'client', 0)
    a.give('FSInitCmdBlock', 'block')
    call('FSMakeDir', 'at folder')
    call('FSMakeDir', 'at empty')
    for k, name in enumerate(ODD):
        call('FSOpenFile', f'odd {k}', 'mode w', 'file')
        a.show(f'odd name {k}', -6 if name in NO_NAMES else 0)
        if name not in NO_NAMES:
            call('FSCloseFile', '*file')
    call('FSOpenFile', 'at same', 'mode r', 'file')
    a.show('the name without its dot', -6)
    call('FSRemove', 'at empty/...')
    a.show('three dots removed', -6)
    call('FSOpenDir', 'at empty', 'file')
    a.show('the folder is still there', 0)
    call('FSCloseDir', '*file')
    # the folders themselves can't be moved, nor put something else in their place
    call('FSRename', 'all saves', 'on the card')
    a.show('all saves moved to the card', -10)
    call('FSRename', 'at empty', 'the card')
    a.show('a folder made the card', -10)
    # written, put on the disk, cut off behind the sixth letter; the card is another folder than the saves
    call('FSOpenFile', 'at cut.sav', 'mode w', 'file')
    call('FSWriteFile', 'saved', 1, len(SAVED), '*file', 0)
    call('FSFlushFile', '*file')
    a.show('put on the disk', 0)
    call('FSSetPosFile', '*file', 6)
    call('FSTruncateFile', '*file')
    a.show('cut off', 0)
    call('FSCloseFile', '*file')
    call('FSOpenFile', 'at cut.sav', 'mode r', 'file')
    call('FSReadFile', 'buffer', 1, 64, '*file', 0)
    a.show('what is left of it', 6)
    call('FSCloseFile', '*file')
    call('FSOpenFile', 'cut on the card', 'mode r', 'file')
    a.show('a save looked for on the card', -6)
    call('FSRemove', 'at cut.sav')
    a.show('and removed', 0)
    # every file handle in use, then a save opened for writing: refused, and left as it was
    call('FSOpenFile', 'at full.sav', 'mode w', 'file')
    call('FSWriteFile', 'saved', 1, len(SAVED), '*file', 0)
    a.show('written', len(SAVED))
    call('FSCloseFile', '*file')
    a.address(30, 'handles')
    a.code(m.li(31, 0))
    a.label('open one more')
    a.address(3, 'client')
    a.address(4, 'block')
    a.address(5, 'content')
    a.address(6, 'mode r')
    a.code(m.mr(7, 30), m.li(8, 0))
    a.call('FSOpenFile')
    a.code(m.cmpwi(3, 0))
    a.jump(m.bne, 'no more')
    a.code(m.addi(30, 30, 4), m.addi(31, 31, 1), m.cmpwi(31, MOST_HANDLES + 1))
    a.jump(m.bne, 'open one more')
    a.label('no more')
    a.show('too many files', -3)
    a.code(m.mr(3, 31))
    a.show('files open', MOST_HANDLES)
    call('FSOpenFile', 'at full.sav', 'mode w', 'file')
    a.show('a save opened then', -3)
    call('FSOpenFile', 'at new.sav', 'mode w', 'file')
    a.show('a new one', -3)
    call('FSCloseFile', '*handles')
    call('FSOpenFile', 'at full.sav', 'mode r', 'file')
    a.show('with one file closed', 0)
    call('FSReadFile', 'buffer', 1, 64, '*file', 0)
    a.show('still in it', len(SAVED))
    call('FSReadFile', 'buffer', 0x40000000, 2, '*file', 0)
    a.show('two gigabytes at once', -0x400)
    a.give('FSDelClient', 'client', 0)
    a.jump(m.b, 'files done')


def game_file():
    a = Program()
    parts = ((coroutines, 'coroutines'), (tasks, 'tasks'), (fast_memory, 'fast memory'), (made_code, 'made code'), (jumps, 'jumps'), (files, 'files'))
    a.enter('main', 31, 30, 29, 28)
    for _, name in parts:
        a.jump(m.b, 'tasks begin' if name == 'tasks' else name)
        a.label(name + ' done')
    a.give('exit', 7)
    a.leave()
    for write, _ in parts:
        write(a)
    a.file.entry = m.TEXT + a.labels['main']
    return a.build(), ''.join(a.expected) + 'end: the game left with 7\n'


def few_handles_file():
    """Opens files until the PC has no more handles, then asks for one whose name it has to look for."""
    a = Program()
    for name, size in (('client', 0x1700), ('block', 0xA80), ('file', 4), ('first', 4)):
        a.data(name, b'\0' * size, 64)
    a.data('content', '/vol/content/a.txt')
    a.data('other capitals', '/vol/content/A.TXT')
    a.data('mode r', 'r')

    def open_file(name, handle):
        for register, what in enumerate(('client', 'block', name, 'mode r', handle), 3):
            a.address(register, what)
        a.code(m.li(8, 0))
        a.call('FSOpenFile')

    a.enter('main')
    a.call('FSInit')
    a.give('FSAddClient', 'client', 0)
    a.give('FSInitCmdBlock', 'block')
    open_file('other capitals', 'first')
    a.show('found with other capitals', 0)
    a.label('open one more')
    open_file('content', 'file')
    a.code(m.cmpwi(3, 0))
    a.jump(m.beq, 'open one more')
    a.show('too many files', -3)
    open_file('other capitals', 'file')
    a.show('with other capitals', -3)
    a.address(3, 'client')
    a.address(4, 'block')
    a.word_at(5, 'first')
    a.code(m.li(6, 0))
    a.call('FSCloseFile')
    open_file('other capitals', 'file')
    a.show('with one file closed', 0)
    a.give('exit', 7)
    a.leave()
    a.file.entry = m.TEXT + a.labels['main']
    return a.build(), ''.join(a.expected) + 'end: the game left with 7\n'


@unittest.skipUnless(game.CXX, 'no C++ compiler on PATH')
class CallsTest(unittest.TestCase):
    maxDiff = None        # (the log of a run elsewhere is all there is to look at)

    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.folder.cleanup)
        cls.content = os.path.join(cls.folder.name, 'content')
        os.makedirs(cls.content)
        with open(os.path.join(cls.content, 'a.txt'), 'wb') as f:
            f.write(b'a')
        code, cls.expected = game_file()
        cls.program, cls.image = game.build_game(cls.folder.name, code)

    def run_game(self, *options):
        with tempfile.TemporaryDirectory(dir=self.folder.name) as save:
            strangers = []
            if game.WINDOWS:          # (half a character, which Windows allows: there is no UTF-8 for it)
                strangers = ['half \ud800']
                with open(os.path.join(save, strangers[0]), 'wb'):
                    pass
            done = subprocess.run([self.program, self.image, f'--content={self.content}', f'--save={save}',
                                   f'--card={os.path.join(self.folder.name, "card")}', *options],
                                  capture_output=True, text=True, errors='replace', timeout=300)
            text = ''.join(line for line in done.stdout.partition('decisions: ')[0].splitlines(True)
                           if 'was not recompiled' not in line and 'a jump out of open' not in line and not line.startswith(('warning: MPWait', 'warning: FS: a request was refused')))
            self.assertEqual((text, done.returncode), (self.expected, 0), done.stderr[-2000:])
            with open(os.path.join(save, 'full.sav'), 'rb') as f:
                self.assertEqual(f.read(), SAVED)
            wanted = ['empty', 'folder', 'full.sav', *strangers]
            if not game.WINDOWS:
                wanted += [os.fsdecode(n) for n in ODD if n not in NO_NAMES and b'/' not in os.fsencode(n)]
            self.assertEqual(sorted(os.listdir(save)), sorted(wanted))

    def test_taking_turns(self):
        for options in ((), ('--seed=5',), ('--seed=9',)):
            with self.subTest(options=options):
                self.run_game(*options)

    @unittest.skipIf(game.WINDOWS, 'Windows has no such limit for a program')
    def test_the_pc_has_no_file_handles_left(self):
        import resource
        with tempfile.TemporaryDirectory(dir=self.folder.name) as folder:
            code, expected = few_handles_file()
            program, image = game.build_game(folder, code)
            done = subprocess.run([program, image, f'--content={self.content}', f'--save={os.path.join(folder, "save")}'],
                                  capture_output=True, text=True, errors='replace', timeout=120,
                                  preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_NOFILE, (40, 40)))
        self.assertEqual((done.stdout.partition('decisions: ')[0], done.returncode), (expected, 0), done.stderr[-2000:])

    def test_side_by_side(self):
        for _ in range(3):
            self.run_game('--parallel')

    @unittest.skipIf(game.WINDOWS, 'Windows has no such limit for a program')
    def test_as_a_mac_starts_a_program(self):
        """With 256 files allowed at once until it asks for more: the game still gets as many as on the console."""
        import resource
        limits = resource.getrlimit(resource.RLIMIT_NOFILE)
        self.addCleanup(resource.setrlimit, resource.RLIMIT_NOFILE, limits)
        resource.setrlimit(resource.RLIMIT_NOFILE, (256, limits[1]))      # (the program inherits it)
        self.run_game()


if __name__ == '__main__':
    unittest.main()
