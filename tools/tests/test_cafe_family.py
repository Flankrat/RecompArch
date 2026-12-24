# SPDX-License-Identifier: GPL-3.0-or-later
"""The Wii U as the program sees it: runtime/cafe built as the family library, a made-up game built by
tools/build_cafe_game.py into a folder, both played by a made-up hub (tools/cafe_test/family_main.cpp). The game
writes on both screens until it is told to leave, and says which buttons it was given. A second one saves, and
is ended or ends itself in the middle of it.

  python -m unittest discover -s tools/tests -p test_cafe_family.py -v
"""
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
import build_cafe_game                                  # noqa: E402
import cafe_library                                     # noqa: E402
import make_rpx as m                                    # noqa: E402
import test_cafe_game as game                           # noqa: E402

RUNTIME = os.path.join(game.ROOT, 'runtime')
RELEASING, EXIT = 2, 3                                  # what ProcUIProcessMessages answers
TELEVISION, GAMEPAD = 0, 1
WIDTH, HEIGHT = 1280, 720
RED = 0xC0000000


def file_call(a, name, client, *arguments):
    """name(client, block, ..., no errors handled); '*': the word at the client's 'file'."""
    a.address(3, 'client ' + client)
    a.address(4, 'block ' + client)
    for register, value in enumerate((*arguments, 0), 5):
        if value == '*':
            a.address(register, 'file ' + client)
            a.code(m.lwz(register, 0, register))
        elif isinstance(value, str):
            a.address(register, value)
        elif value > 0x7FFF:
            a.code(m.lis(register, value >> 16))
        else:
            a.code(m.li(register, value))
    a.call(name)


OLD, NEW = b'the save from before', b'half of'
PIECES = 10


def game_file(slow=False, restless=False):
    """slow: when it is asked to save, it takes three seconds. restless: it draws one picture after the other, without a pause."""
    a = game.Assembler()
    if slow:
        a.data('client a', b'\0' * 0x1700, 64)
        a.data('block a', b'\0' * 0xA80, 64)
        a.data('file a', b'\0' * 4)
        a.data('old', OLD, 64)
        a.data('at save', '/vol/save/save.sav')
        a.data('mode', 'w')
    a.data('status', b'\0' * 0xAC, 4)
    a.data('error', b'\0' * 4)
    a.data('text', 'A\nL')
    a.data('jumped', 'the time jumped\n')
    a.data('pressed', 'pressed %x\n')
    a.data('saved', 'asked to save\n')
    a.data('left', 'left the loop\n')
    a.data('released', 'released %x\n')

    def screens(name, *more):
        for screen in (TELEVISION, GAMEPAD):
            a.code(m.li(3, screen), *more)
            a.call(name)

    a.enter('save', 31)
    a.address(3, 'saved')
    a.call('OSReport')
    if slow:
        a.call('FSInit')
        a.address(3, 'client a')
        a.code(m.li(4, 0))
        a.call('FSAddClient')
        a.address(3, 'block a')
        a.call('FSInitCmdBlock')
        file_call(a, 'FSOpenFile', 'a', 'at save', 'mode', 'file a')
        a.code(m.li(31, PIECES))
        a.label('next piece')
        file_call(a, 'FSWriteFile', 'a', 'old', 1, len(OLD), '*', 0)
        a.code(m.li(3, 0), m.lis(4, 0x11D))              # 0.3 seconds
        a.call('OSSleepTicks')
        a.code(m.addic_(31, 31, -1))
        a.jump(m.bne, 'next piece')
        file_call(a, 'FSCloseFile', 'a', '*')
    a.code(m.li(3, 0))
    a.leave()

    a.enter('main', 31, 30)
    a.address(3, 'save')
    a.call('ProcUIInit', 'proc_ui')
    a.call('VPADInit', 'vpad')
    a.call('OSScreenInit')
    a.code(m.li(3, TELEVISION), m.lis(4, 0xF400))
    a.call('OSScreenSetBufferEx')
    a.code(m.li(3, GAMEPAD), m.lis(4, 0xF480))
    a.call('OSScreenSetBufferEx')
    screens('OSScreenEnableEx', m.li(4, 1))
    a.call('OSGetTime')
    a.code(m.mr(31, 4))
    a.label('again')
    a.code(m.li(3, 1))
    a.call('ProcUIProcessMessages', 'proc_ui')
    a.code(m.cmpwi(3, EXIT))
    a.jump(m.beq, 'leave')
    a.code(m.cmpwi(3, RELEASING))
    a.jump(m.bne, 'draw')
    a.call('ProcUIDrawDoneRelease', 'proc_ui')
    a.jump(m.b, 'again')
    a.label('draw')
    a.call('OSGetTime')                                  # (its lower half does)
    a.code(m.subf(5, 31, 4), m.mr(31, 4), m.lis(6, 0x298), m.subf(5, 6, 5), m.cmpwi(5, 0))
    a.jump(m.bgt, 'it jumped')                           # 0.7 seconds since the last picture: while it was paused?
    a.label('time looked at')
    a.address(4, 'status')
    a.address(6, 'error')
    a.code(m.li(3, 0), m.li(5, 1))
    a.call('VPADRead', 'vpad')
    a.address(4, 'status', 4)
    a.code(m.lwz(4, 0, 4), m.cmpwi(4, 0))
    a.jump(m.beq, 'nothing pressed')
    a.address(3, 'pressed')
    a.call('OSReport')
    a.label('nothing pressed')
    a.address(4, 'status', 8)
    a.code(m.lwz(4, 0, 4), m.cmpwi(4, 0))
    a.jump(m.beq, 'nothing released')
    a.address(3, 'released')
    a.call('OSReport')
    a.label('nothing released')
    screens('OSScreenClearBufferEx', m.lis(4, RED >> 16))
    a.address(6, 'text')
    a.code(m.li(3, TELEVISION), m.li(4, 0), m.li(5, 0))
    a.call('OSScreenPutFontEx')
    screens('OSScreenFlipBuffersEx')
    if not restless:
        a.code(m.li(3, 0), m.lis(4, 15), m.ori(4, 4, 0xCE61))    # a sixtieth of a second
        a.call('OSSleepTicks')
    a.jump(m.b, 'again')
    a.label('leave')
    a.address(3, 'left')
    a.call('OSReport')
    a.call('ProcUIShutdown', 'proc_ui')
    a.code(m.li(3, 5))
    a.call('exit')
    a.leave()
    a.label('it jumped')
    a.address(3, 'jumped')
    a.call('OSReport')
    a.jump(m.b, 'time looked at')
    a.file.entry = m.TEXT + a.labels['main']
    return a.build()


def touched_game_file():
    """Lets the GamePad shake for half a second, says how it starts what lies in its content folder, and says where its
    screen is touched (the raw place: x in the upper half of the first number, y in that of the second)."""
    a = game.Assembler()
    a.data('status', b'\0' * 0xAC, 4)
    a.data('error', b'\0' * 4)
    a.data('pattern', b'\xFF' * 15)
    a.data('touched', 'touched %x %x\n')
    a.data('calibrated', 'at %x\n')
    a.data('point', b'\0' * 8, 4)
    a.data('client a', b'\0' * 0x1700, 64)
    a.data('block a', b'\0' * 0xA80, 64)
    a.data('file a', b'\0' * 4)
    a.data('read', b'\0' * 64, 64)
    a.data('at content', '/vol/content/hello.txt')
    a.data('mode', 'r')
    a.data('reads', 'content: %s\n')
    a.data('argument', 'called %s\n')
    a.label('nothing to save')
    a.code(m.BLR)
    a.enter('main', 31)
    a.code(m.lwz(4, 0, 4))
    a.address(3, 'argument')
    a.call('OSReport')
    a.address(3, 'nothing to save')
    a.call('ProcUIInit', 'proc_ui')
    a.call('VPADInit', 'vpad')
    a.call('OSScreenInit')
    for screen, buffer in ((TELEVISION, 0xF400), (GAMEPAD, 0xF480)):
        a.code(m.li(3, screen), m.lis(4, buffer))
        a.call('OSScreenSetBufferEx')
        a.code(m.li(3, screen), m.li(4, 1))
        a.call('OSScreenEnableEx')
    a.call('FSInit')
    a.address(3, 'client a')
    a.code(m.li(4, 0))
    a.call('FSAddClient')
    a.address(3, 'block a')
    a.call('FSInitCmdBlock')
    file_call(a, 'FSOpenFile', 'a', 'at content', 'mode', 'file a')
    file_call(a, 'FSReadFile', 'a', 'read', 1, 32, '*', 0)
    a.address(3, 'reads')
    a.address(4, 'read')
    a.call('OSReport')
    a.code(m.li(3, 0), m.li(5, 60))
    a.address(4, 'pattern')
    a.call('VPADControlMotor', 'vpad')
    a.code(m.li(31, 0))
    a.label('again')
    a.code(m.li(3, 1))
    a.call('ProcUIProcessMessages', 'proc_ui')
    a.code(m.cmpwi(3, EXIT))
    a.jump(m.beq, 'leave')
    a.code(m.cmpwi(3, RELEASING))
    a.jump(m.bne, 'look')
    a.call('ProcUIDrawDoneRelease', 'proc_ui')
    a.jump(m.b, 'again')
    a.label('look')
    a.address(4, 'status')
    a.address(6, 'error')
    a.code(m.li(3, 0), m.li(5, 1))
    a.call('VPADRead', 'vpad')
    a.address(6, 'status')
    a.code(m.lwz(4, 0x50, 6), m.slwi(4, 4, 16), m.lwz(5, 0x54, 6), m.subf(7, 31, 5), m.cmpwi(7, 0), m.mr(31, 5))
    a.jump(m.beq, 'the same')
    a.address(3, 'touched')
    a.call('OSReport')
    for size in 0, 1, 2:                                 # the same point on pictures of three sizes
        a.address(5, 'point')
        a.address(6, 'status', 0x52)
        a.code(m.li(3, 0), m.li(4, size))
        a.call('VPADGetTPCalibratedPointEx', 'vpad')
        a.address(4, 'point')
        a.code(m.lwz(4, 0, 4))
        a.address(3, 'calibrated')
        a.call('OSReport')
    a.label('the same')
    for screen in (TELEVISION, GAMEPAD):
        a.code(m.li(3, screen), m.lis(4, RED >> 16))
        a.call('OSScreenClearBufferEx')
        a.code(m.li(3, screen))
        a.call('OSScreenFlipBuffersEx')
    a.code(m.li(3, 0), m.lis(4, 15))
    a.call('OSSleepTicks')
    a.jump(m.b, 'again')
    a.label('leave')
    a.call('ProcUIShutdown', 'proc_ui')
    a.code(m.li(3, 5))
    a.call('exit')
    a.leave()
    a.file.entry = m.TEXT + a.labels['main']
    return a.build()


def busy_game_file():
    """Counts without a pause and only now and then looks whether it is to leave."""
    a = game.Assembler()
    a.label('nothing to save')
    a.code(m.BLR)
    a.enter('main', 31)
    a.address(3, 'nothing to save')
    a.call('ProcUIInit', 'proc_ui')
    a.label('again')
    a.code(m.lis(4, 0x20), m.mtctr(4), m.bdnz(0), m.li(3, 1))
    a.call('ProcUIProcessMessages', 'proc_ui')
    a.code(m.cmpwi(3, EXIT))
    a.jump(m.beq, 'leave')
    a.code(m.cmpwi(3, RELEASING))
    a.jump(m.bne, 'again')
    a.call('ProcUIDrawDoneRelease', 'proc_ui')
    a.jump(m.b, 'again')
    a.label('leave')
    a.call('ProcUIShutdown', 'proc_ui')
    a.code(m.li(3, 5))
    a.call('exit')
    a.leave()
    a.file.entry = m.TEXT + a.labels['main']
    return a.build()


def small_things_game_file():
    """Says what a few small functions of the console answer, then asks for the console's menu, twice, and leaves when told to."""
    a = game.Assembler()
    a.data('in', b'\x01\x02\x03\x04')
    a.data('out', b'\0' * 4)
    a.data('setting', b'cafe.nonsense'.ljust(0x54, b'\0'))
    a.data('language', b'cafe.language'.ljust(0x4C, b'\0') + struct.pack('>2I', 4, 0))
    a.data('says', '%s %x\n')
    for name in ('turned', 'nonsense', 'known', 'menu', 'left'):
        a.data(name, name)

    def say(name):                               # and r5
        a.address(3, 'says')
        a.address(4, name)
        a.call('OSReport')
    a.label('nothing to save')
    a.code(m.BLR)
    a.enter('main', 31)
    a.address(3, 'nothing to save')
    a.call('ProcUIInit', 'proc_ui')
    a.address(3, 'out')
    a.address(4, 'in')
    a.code(m.li(5, 1), m.li(6, 2))               # one word, its four bytes turned round
    a.call('DMAECopyMem', 'dmae')
    a.address(5, 'out')
    a.code(m.lwz(5, 0, 5))
    say('turned')
    for setting, name in (('setting', 'nonsense'), ('language', 'known')):
        a.code(m.li(3, 1), m.li(4, 1))
        a.address(5, setting)
        a.call('UCReadSysConfig')
        a.code(m.mr(5, 3))
        say(name)
    for _ in range(2):
        a.call('SYSLaunchMenu', 'sysapp')
        a.code(m.mr(5, 3))
        say('menu')
    a.label('again')
    a.code(m.li(3, 1))
    a.call('ProcUIProcessMessages', 'proc_ui')
    a.code(m.cmpwi(3, EXIT))
    a.jump(m.beq, 'leave')
    a.code(m.cmpwi(3, RELEASING))
    a.jump(m.bne, 'wait')
    a.call('ProcUIDrawDoneRelease', 'proc_ui')
    a.label('wait')
    a.code(m.li(3, 0), m.lis(4, 15))
    a.call('OSSleepTicks')
    a.jump(m.b, 'again')
    a.label('leave')
    a.code(m.li(5, 0))
    say('left')
    a.call('ProcUIShutdown', 'proc_ui')
    a.code(m.li(3, 5))
    a.call('exit')
    a.leave()
    a.file.entry = m.TEXT + a.labels['main']
    return a.build()


def missing_function_game_file(calls):
    """Has a function that the console doesn't have, and calls it if it is to."""
    a = game.Assembler()
    a.data('went on', 'went on\n')
    a.enter('main')
    if not calls:
        a.jump(m.b, 'past it')
    a.call('NoConsoleHasThis')
    a.label('past it')
    a.address(3, 'went on')
    a.call('OSReport')
    a.code(m.li(3, 5))
    a.call('exit')
    a.leave()
    a.file.entry = m.TEXT + a.labels['main']
    return a.build()


def small_data_game_file():
    """Says what registers 13 and 2 hold when a thread begins that was there before the program: the cores' first threads,
    and those that run the program's deallocators (of a thread that is joined: core 1's; of a detached one: its own core's)."""
    a = game.Assembler()
    a.data('made', b'\0' * 0x6A0, 8)
    a.data('stack', b'\0' * 0x1000, 8)
    texts = ('main', 'thread', 'freed')
    for name in texts:
        a.data('says ' + name, name + ' %d: %x %x\n')

    def say(name):
        a.code(m.mr(30, 13), m.mr(31, 2))
        a.call('OSGetCoreId')
        a.code(m.mr(4, 3), m.mr(5, 30), m.mr(6, 31))
        a.address(3, 'says ' + name)
        a.call('OSReport')
    for name in texts[1:]:
        a.enter(name, 30, 31)
        say(name)
        a.code(m.li(3, 0))
        a.leave()
    a.enter('main', 30, 31)
    say('main')
    # a thread of its own on core 1, joined
    a.address(3, 'made')
    a.address(4, 'thread')
    a.code(m.li(5, 0), m.li(6, 0))
    a.address(7, 'stack', 0x1000)
    a.code(m.li(8, 0x1000), m.li(9, 16), m.li(10, 2))
    a.call('OSCreateThread')
    a.address(3, 'made')
    a.address(4, 'freed')
    a.call('OSSetThreadDeallocator')
    a.address(3, 'made')
    a.call('OSResumeThread')
    a.address(3, 'made')
    a.code(m.li(4, 0))
    a.call('OSJoinThread')
    # the other cores' first threads, detached
    for core in (0, 2):
        a.code(m.li(3, core))
        a.call('OSGetDefaultThread')
        a.code(m.mr(30, 3))
        a.address(4, 'freed')
        a.call('OSSetThreadDeallocator')
        a.code(m.mr(3, 30))
        a.call('OSDetachThread')
        a.code(m.mr(3, 30))
        a.address(4, 'thread')
        a.code(m.li(5, 0), m.li(6, 0))
        a.call('OSRunThread')
    a.code(m.li(3, 0), m.lis(4, 0x200))          # (half a second)
    a.call('OSSleepTicks')
    a.code(m.li(3, 5))
    a.call('exit')
    a.leave()
    a.file.entry = m.TEXT + a.labels['main']
    a.file.sda, a.file.sda2 = m.DATA + 0x8000, m.DATA + 0x9000
    return a.build()


def failing_game_file():
    a = game.Assembler()
    a.data('last words', 'no way to go on')
    a.enter('main')
    a.address(3, 'last words')
    a.call('OSFatal')
    a.leave()
    a.file.entry = m.TEXT + a.labels['main']
    return a.build()


LARGE = 32 << 20


def saving_game_file(ends, removes=(), before=True, half=True):
    """Saves twice, the second time only half. Then it ends itself, with two writes still under way (ends), or it
    never listens to being told to leave. removes: the saves it removes in between; before, half: without the
    first or the second time."""
    a = game.Assembler()
    for client in 'ab':
        a.data('client ' + client, b'\0' * 0x1700, 64)
        a.data('block ' + client, b'\0' * 0xA80, 64)
        a.data('file ' + client, b'\0' * 4)
    a.data('old', OLD, 64)
    a.data('new', NEW, 64)
    for name in ('save', 'large', 'last', 'short'):
        a.data('at ' + name, f'/vol/save/{name}.sav')
    a.data('mode', 'w')
    a.data('says', '%s %d\n')
    a.data('half', 'half saved')
    a.data('opened', 'opened')
    a.data('told', b'\0' * 12)

    def call(*arguments):
        file_call(a, *arguments)

    a.label('told so')
    a.code(m.BLR)
    a.enter('main', 31)
    a.call('FSInit')
    for client in 'ab':
        a.address(3, 'client ' + client)
        a.code(m.li(4, 0))
        a.call('FSAddClient')
        a.address(3, 'block ' + client)
        a.call('FSInitCmdBlock')

    def say(what):                               # and the last answer
        a.code(m.mr(5, 3))
        a.address(3, 'says')
        a.address(4, what)
        a.call('OSReport')

    if before:
        for name, content, size in (('save', 'old', len(OLD)), ('short', 'old', len(OLD)), ('short', 'new', len(NEW))):
            call('FSOpenFile', 'a', 'at ' + name, 'mode', 'file a')
            if name == 'save':
                say('opened')
            call('FSWriteFile', 'a', content, 1, size, '*', 0)
            call('FSCloseFile', 'a', '*')
    for name in removes:
        call('FSRemove', 'a', 'at ' + name)
    if ends:
        call('FSOpenFile', 'a', 'at large', 'mode', 'file a')
        call('FSOpenFile', 'b', 'at last', 'mode', 'file b')
        a.address(31, 'told')
        a.address(4, 'told so')
        a.code(m.stw(4, 0, 31))
        # (a large one keeps the PC busy; the other has to wait for it, and the game is gone by then)
        for client, source, size in (('a', 0x30000000, LARGE), ('b', 'old', len(OLD))):
            a.code(m.stw(31, 8, 1))              # (the ninth parameter)
            call('FSWriteFileAsync', client, source, 1, size, '*', 0)
        a.code(m.li(3, 5))
        a.call('exit')
    else:
        if half:
            call('FSOpenFile', 'a', 'at save', 'mode', 'file a')
            call('FSWriteFile', 'a', 'new', 1, len(NEW), '*', 0)
            call('FSOpenFile', 'b', 'at last', 'mode', 'file b')
            call('FSWriteFile', 'b', 'new', 1, len(NEW), '*', 0)
            say('half')
        a.label('for ever')
        a.code(m.li(3, 0), m.lis(4, 15))
        a.call('OSSleepTicks')
        a.jump(m.b, 'for ever')
    a.leave()
    a.file.entry = m.TEXT + a.labels['main']
    return a.build()


WHOLE, LONGER, PART = b'the whole save', b'a whole new save, longer', b'part'
CONTENTS = {'whole': WHOLE, 'longer': LONGER, 'part': PART}


def steps_game_file(steps):
    """A game that does the given file steps in order, on /vol/save, with one client:
    ('mkdir', d) ('open', f) for 'w' ('write', 'whole'|'longer'|'part') ('close',) ('remove', f) ('rename', f, g)
    ('say', words): says them and the last answer; ('sleep', seconds); ('exit',): ends itself;
    ('stuck',): its only thread waits for good; ('for ever',): never listens to being told to leave."""
    a = game.Assembler()
    a.data('client a', b'\0' * 0x1700, 64)
    a.data('block a', b'\0' * 0xA80, 64)
    a.data('file a', b'\0' * 4)
    for name, content in CONTENTS.items():
        a.data(name, content, 64)
    a.data('mode', 'w')
    a.data('says', '%s %d\n')
    texts = {}

    def text(words):                             # each text once in the game's data
        if words not in texts:
            texts[words] = f'text {len(texts)}'
            a.data(texts[words], words)
        return texts[words]

    a.enter('main', 31)
    a.call('FSInit')
    a.address(3, 'client a')
    a.code(m.li(4, 0))
    a.call('FSAddClient')
    a.address(3, 'block a')
    a.call('FSInitCmdBlock')
    for kind, *what in steps:
        at = ['/vol/save/' + name for name in what if isinstance(name, str)]
        if kind == 'mkdir':
            file_call(a, 'FSMakeDir', 'a', text(at[0]))
        elif kind == 'open':
            file_call(a, 'FSOpenFile', 'a', text(at[0]), 'mode', 'file a')
        elif kind == 'write':
            file_call(a, 'FSWriteFile', 'a', what[0], 1, len(CONTENTS[what[0]]), '*', 0)
        elif kind == 'close':
            file_call(a, 'FSCloseFile', 'a', '*')
        elif kind == 'remove':
            file_call(a, 'FSRemove', 'a', text(at[0]))
        elif kind == 'rename':
            file_call(a, 'FSRename', 'a', text(at[0]), text(at[1]))
        elif kind == 'say':
            a.code(m.mr(5, 3))
            a.address(3, 'says')
            a.address(4, text(what[0]))
            a.call('OSReport')
        elif kind == 'sleep':                    # (the timer runs at 62,156,250 a second)
            a.code(m.li(3, 0), m.lis(4, int(what[0] * 62156250) >> 16))
            a.call('OSSleepTicks')
        elif kind == 'exit':
            a.code(m.li(3, 5))
            a.call('exit')
        elif kind == 'stuck':
            a.call('OSGetCurrentThread')
            a.call('OSSuspendThread')
        elif kind == 'for ever':
            a.label('for ever')
            a.code(m.li(3, 0), m.lis(4, 15))
            a.call('OSSleepTicks')
            a.jump(m.b, 'for ever')
    a.leave()
    a.file.entry = m.TEXT + a.labels['main']
    return a.build()


@unittest.skipUnless(game.CXX, 'no C++ compiler on PATH')
class FamilyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.here = folder.name
        with open(os.path.join(cls.here, 'game.rpx'), 'wb') as out:
            out.write(game_file())
        cls.image = os.path.join(cls.here, 'game', 'cafe_image.bin')
        build_cafe_game.main([os.path.join(cls.here, 'game.rpx'), '--out', os.path.dirname(cls.image)])
        shared = [] if game.WINDOWS else ['-fPIC', '-fvisibility=hidden']
        sources = [*game.system_sources(),
                   *glob.glob(os.path.join(RUNTIME, 'cpu', 'interp', '*.cpp')),
                   *(os.path.join(RUNTIME, 'platform', *name.split('/')) for name in
                     (('win32/fiber.cpp', 'win32/stack_reserve.cpp') if game.WINDOWS else ('linux/fiber.cpp',)))]
        objects = game.compile_all(sources, cls.here, extra=shared)
        cls.library = os.path.join(cls.here, 'recomparch_wiiu.dll')
        subprocess.run([*game.CXX, '-shared', *(['-luser32'] if game.WINDOWS else ['-pthread']), '-o', cls.library, *objects,
                        *([] if game.WINDOWS else ['-ldl'])], check=True)
        cls.hub = os.path.join(cls.here, 'hub.exe')
        subprocess.run([*game.CXX, '-std=c++20', *([] if game.WINDOWS else ['-pthread']), '-o', cls.hub,
                        os.path.join(game.ROOT, 'tools', 'cafe_test', 'family_main.cpp'), *([] if game.WINDOWS else ['-ldl'])], check=True)

    def play(self, *options, image=None, **environment):
        done = subprocess.run([self.hub, self.library, image or self.image, os.path.join(self.here, 'saves'), *options],
                              capture_output=True, text=True, timeout=120, env={**os.environ, **environment})
        lines = [line for line in done.stdout.splitlines() if not line.startswith('[debug]')]
        return done.returncode, lines

    def test_plays_pauses_and_leaves(self):
        picture = os.path.join(self.here, 'last.ppm')
        # (the pad's lower button, which the GamePad calls B, and its left shoulder)
        status, lines = self.play('--press=1:0x1100', '--pause=2', '--seconds=5', f'--picture={picture}')
        text = '\n'.join(lines)
        self.assertEqual(status, 0, text)
        said = [line.split('] ', 2)[-1] for line in lines if '[OSConsole]' in line]
        self.assertEqual(said, ['pressed 4020', 'released 4020', 'asked to save', 'left the loop'], text)
        for line in ('paused: stood still', 'resumed: goes on', '[info] the game ended itself (5)', 'stop: 0'):
            self.assertIn(line, lines)
        with open(picture, 'rb') as f:
            data = f.read()
        head = b'P6 %d %d 255\n' % (WIDTH, HEIGHT)
        self.assertTrue(data.startswith(head))
        pixels = data[len(head):]

        def pixel(x, y):
            at = (y * WIDTH + x) * 3
            return tuple(pixels[at:at + 3])
        self.assertEqual(pixel(700, 400), (0xC0, 0, 0))
        # the letter: five by seven points, each two wide and three high, three in and two down
        def letter(line):
            return [''.join('#' if pixel(3 + 2 * x, 24 * line + 2 + 3 * y) == (255, 255, 255) else '.' for x in range(5)) for y in range(7)]
        self.assertEqual(letter(0), ['.###.', '#...#', '#...#', '#####', '#...#', '#...#', '#...#'])
        self.assertEqual(letter(1), ['#....', '#....', '#....', '#....', '#....', '#....', '#####'])

    def test_the_gamepads_picture(self):
        status, lines = self.play('--seconds=1', '--set=screen=gamepad')
        self.assertEqual(status, 0, lines)
        self.assertTrue(lines[-1].endswith('854 x 480'), lines[-1])

    def players_program(self, name, picked, content):
        """A program as a player has it, and the one library made of it; (what is picked, the library)."""
        folder = os.path.join(self.here, name)
        file = os.path.join(folder, *picked.split('/'))
        os.makedirs(os.path.dirname(file))
        with open(file, 'wb') as out:
            out.write(touched_game_file())
        if content:
            os.makedirs(os.path.join(folder, content))
            with open(os.path.join(folder, content, 'hello.txt'), 'w', encoding='ascii') as out:
                out.write('from ' + name)
        os.makedirs(os.path.join(folder, 'meta', 'meta.xml'))        # (no file: that must not end the program)
        library = os.path.join(folder, "the game's code" + ('.dll' if game.WINDOWS else '.so'))
        whole = os.path.basename(os.path.dirname(file)) == 'code'
        self.assertIsNone(cafe_library.build(folder if whole else file, library, os.path.join(folder, 'work'), stamp='made by a test'))
        with open(library, 'rb') as f:
            self.assertIn(b'made by a test\0', f.read())
        return folder if whole else file, library

    def test_a_players_program_with_one_library(self):
        # as the hub keeps a .rpx (rom.bin), and a decrypted program's folder, its folders spelled in another way
        for name, picked, content in (("the player's file", 'rom.bin', 'content'), ('a whole program', 'code/game.rpx', 'Content')):
            file, library = self.players_program(name, picked, content)
            for compiled in '10':
                with self.subTest(name=name, compiled=compiled):
                    status, lines = self.play(f'--code={library}', f'--set=compiled={compiled}', '--set=screen=gamepad',
                                              '--touch=1:0.5,-0.5;-1,1', '--seconds=2', image=file)
                    self.assertEqual(status, 0, lines)
                    said = [line.split('] ', 2)[-1] for line in lines if '[OSConsole]' in line]
                    self.assertEqual(said[0], 'called program.rpx' if picked == 'rom.bin' else 'called game.rpx')
                    places = [line for line in said if not line.startswith('at ')]
                    self.assertEqual(places[1:], [f'content: from {name}', 'touched bbc0000 4990001', 'touched 0 0', 'touched 5c0000 f6c0001', 'touched 0 0'], lines)
                    # three quarters to the right and down: 1439, 810; 959, 540; 640, 360 (the raw point is a whole number, so one less)
                    at = [divmod(int(line[3:], 16), 0x10000) for line in said if line.startswith('at ')]
                    for (x, y), (width, height) in zip(at, ((1920, 1080), (1280, 720), (854, 480))):
                        self.assertAlmostEqual(x, width * 0.75, delta=1.5)
                        self.assertAlmostEqual(y, height * 0.75, delta=1.5)
                    self.assertEqual(at[6:9], [(0, 0)] * 3)      # (the upper left corner)
                    self.assertIn('the pad shook: 1', lines)
                    self.assertIn('[info] the game ended itself (5)', lines)
                    self.assertEqual(any('everything is interpreted' in line for line in lines), compiled == '0', lines)
            # the television is shown: there is nothing to touch on it
            status, lines = self.play(f'--code={library}', '--set=screen=tv', '--touch=1:0.5,-0.5', '--seconds=2', image=file)
            self.assertEqual(status, 0, lines)
            self.assertFalse([line for line in lines if '] touched ' in line and not line.endswith('touched 0 0')], lines)

    def test_a_program_whose_content_folder_is_missing_says_so(self):
        file, library = self.players_program('alone', 'rom.bin', None)
        status, lines = self.play(f'--code={library}', '--seconds=1', image=file)
        self.assertEqual(status, 1, lines)                       # (the hub counts what the player is told)
        self.assertEqual([line.split(':')[0] for line in lines if line.startswith('[notice]')], ['[notice] Files of this program are missing'], lines)
        self.assertIn('[info] the game ended itself (5)', lines)

    def test_a_game_slower_than_the_console_leaves_too(self):
        # interpreted, it falls behind the console's time on any PC: seconds, after four of them
        with open(os.path.join(self.here, 'busy.rpx'), 'wb') as out:
            out.write(busy_game_file())
        build_cafe_game.main([os.path.join(self.here, 'busy.rpx'), '--out', os.path.join(self.here, 'busy')])
        status, lines = self.play('--set=compiled=0', '--seconds=4', image=os.path.join(self.here, 'busy', 'cafe_image.bin'))
        self.assertEqual(status, 0, lines)
        self.assertIn('[info] the game ended itself (5)', lines)

    def test_the_other_screen_while_it_plays(self):
        status, lines = self.play('--then-set=1:screen=gamepad', '--seconds=2')
        self.assertEqual(status, 0, lines)
        self.assertTrue(lines[-1].endswith('854 x 480'), lines[-1])

    def test_a_program_without_its_library_is_refused(self):
        file = os.path.join(self.here, 'game.rpx')
        for code in ((), (f'--code={self.library} gone',)):
            status, lines = self.play(*code, image=file)
            self.assertEqual((status, lines[-1]), (1, "not opened: The game's code hasn't been built yet. Build the game first."))
        status, lines = self.play(f'--code={self.library}', image=file + ' gone')
        self.assertEqual((status, lines[-1]), (1, "not opened: The game's file or folder isn't there any more."))

    def test_side_by_side(self):
        status, lines = self.play('--seconds=1', '--set=cores=side')
        self.assertEqual(status, 0, lines)

    def saving_game(self, name, ends, **how):
        """Builds that game: its image and its folder of saves, empty."""
        with open(os.path.join(self.here, name + '.rpx'), 'wb') as out:
            out.write(saving_game_file(ends, **how))
        build_cafe_game.main([os.path.join(self.here, name + '.rpx'), '--out', os.path.join(self.here, name)])
        shutil.rmtree(os.path.join(self.here, 'saves'), ignore_errors=True)
        return os.path.join(self.here, name, 'cafe_image.bin'), os.path.join(self.here, 'saves', 'wiiu', 'save')

    def check_saves(self, saves, **wanted):
        found = {}
        for name in os.listdir(saves):
            with open(os.path.join(saves, name), 'rb') as f:
                found[name.removesuffix('.sav')] = f.read()
        self.assertEqual(sorted(found), sorted(wanted))
        for name, content in wanted.items():
            self.assertTrue(found[name] == content, f'{name}: {len(found[name])} bytes, {found[name][:40]}')

    def cut_off(self, image, saves, *told, **environment):
        """Plays a game that has to be ended. told: words of the notice about it; none: there is none."""
        status, lines = self.play('--seconds=2', image=image, **environment)
        there = sorted(os.path.relpath(os.path.join(at, f), os.path.dirname(saves)) for at, _, files in os.walk(os.path.dirname(saves)) for f in files)
        self.assertEqual(status, len(told), (lines, there))      # (the hub counts what the player is told)
        notices = [line for line in lines if line.startswith('[notice]')]
        self.assertEqual(len(notices), len(told), lines)
        for notice, words in zip(notices, told):
            self.assertRegex(notice, 'The last save does not count: .*' + words)
        for line in ('stop: 0', '[info] the game was ended: it did not leave by itself'):
            self.assertIn(line, lines)
        self.assertEqual(sorted(os.listdir(os.path.dirname(saves))), ['save', 'sdcard'])
        return lines

    def test_a_save_cut_off_goes_back_to_the_one_before(self):
        for removes in ((), ('save', 'short')):                  # (removed first: many games write a save anew that way)
            with self.subTest(removes=removes):
                image, saves = self.saving_game('stubborn', ends=False, removes=removes)
                lines = self.cut_off(image, saves, 'The save from before that was kept')
                self.assertTrue(any('half saved' in line for line in lines), lines)
                self.check_saves(saves, save=OLD, short=NEW)

    def test_a_first_save_cut_off_is_not_said_to_be_kept(self):
        image, saves = self.saving_game('beginner', ends=False, before=False)
        self.cut_off(image, saves, 'there was no save of that name before')
        self.check_saves(saves)

    def test_a_save_removed_long_ago_stays_removed(self):
        image, saves = self.saving_game('remover', ends=False, removes=('short',), half=False)
        self.cut_off(image, saves, RECOMP_TEST_QUIET='1000')
        self.check_saves(saves, save=OLD)
        # just now: the new one may have been about to come. (The quiet time is longer here than any PC takes for this)
        self.cut_off(image, saves, 'was kept', RECOMP_TEST_QUIET='100000')
        self.check_saves(saves, save=OLD, short=NEW)
        image, saves = self.saving_game('remover too', ends=True, removes=('short',))
        status, lines = self.play(image=image)
        self.assertEqual(status, 0, lines)
        self.check_saves(saves, save=OLD, large=bytes(LARGE), last=OLD)
        self.assertEqual(sorted(os.listdir(os.path.dirname(saves))), ['save', 'sdcard'])

    def test_a_removed_save_when_the_program_itself_is_ended(self):
        self.test_a_save_when_the_program_itself_is_ended(('save', 'short'))

    def test_a_save_when_the_program_itself_is_ended(self, removes=()):
        image, saves = self.saving_game('stubborn too', ends=False, removes=removes)
        with subprocess.Popen([self.hub, self.library, image, os.path.join(self.here, 'saves')], stdout=subprocess.PIPE, text=True) as hub:
            for line in hub.stdout:
                if 'half saved' in line:
                    break
            hub.kill()
        # (nobody was there to put it back)
        self.check_saves(saves, save=NEW, last=NEW, **({} if removes else {'short': NEW}))
        copy = os.path.join(os.path.dirname(saves), 'unfinished', 'save', 'save.sav')
        with open(copy, 'rb') as f:
            self.assertEqual(f.read(), OLD)
        # the next start does: here one that is stopped before the game writes again, or after, which is the same
        status, lines = self.play('--seconds=1', image=image)
        self.assertIn('stop: 0', lines)
        self.assertTrue(any('ended while it was saving' in line for line in lines), lines)
        self.assertFalse(os.path.exists(copy))
        with open(os.path.join(saves, 'save.sav'), 'rb') as f:
            self.assertEqual(f.read(), OLD)

    def test_what_was_being_written_when_the_game_ended_is_written(self):
        image, saves = self.saving_game('leaver', ends=True)
        for _ in range(3):
            status, lines = self.play(image=image)
            self.assertEqual(status, 0, lines)
            self.assertIn('[info] the game ended itself (5)', lines)
            self.check_saves(saves, save=OLD, large=bytes(LARGE), last=OLD, short=NEW)

    def test_a_save_that_takes_long_is_finished(self):
        with open(os.path.join(self.here, 'slow.rpx'), 'wb') as out:
            out.write(game_file(slow=True))
        build_cafe_game.main([os.path.join(self.here, 'slow.rpx'), '--out', os.path.join(self.here, 'slow')])
        shutil.rmtree(os.path.join(self.here, 'saves'), ignore_errors=True)
        status, lines = self.play('--seconds=1', image=os.path.join(self.here, 'slow', 'cafe_image.bin'))
        self.assertEqual(status, 0, lines)
        self.assertIn('[info] the game ended itself (5)', lines)
        self.check_saves(os.path.join(self.here, 'saves', 'wiiu', 'save'), save=OLD * PIECES)

    def test_a_full_disk_is_told_and_the_old_save_stays(self):
        image, saves = self.saving_game('full disk', ends=True)
        self.play(image=image)
        # Nothing longer than that fits any more, copies included: with 7 bytes the short save can be copied, and
        # writing the longer one fails; of the others there is no copy, so the game may not open them for writing.
        for most in (len(NEW), 0):
            status, lines = self.play(image=image, RECOMP_TEST_DISK_FULL=str(most))
            self.assertEqual(status, 1, lines)
            self.assertEqual([line.split(':')[0] for line in lines if line.startswith('[notice]')], ['[notice] The game could not save'])
            self.assertTrue(any('opened -12' in line for line in lines), lines)      # (no room)
            self.check_saves(saves, save=OLD, large=bytes(LARGE), last=OLD, short=NEW)

    # The orders of file calls rev-wiiu5 found in #106's recheck (reviews/106-hands.md): after each, the save must be
    # the whole old one or the whole new one, never half and never gone.
    def steps_game(self, name, steps):
        """Builds a steps_game_file game; its image."""
        with open(os.path.join(self.here, name + '.rpx'), 'wb') as out:
            out.write(steps_game_file(steps))
        build_cafe_game.main([os.path.join(self.here, name + '.rpx'), '--out', os.path.join(self.here, name)])
        return os.path.join(self.here, name, 'cafe_image.bin')

    def start_with(self, steps=(('open', 'save.sav'), ('write', 'whole'), ('close',), ('exit',))):
        """An empty folder of saves, then a game that leaves the old saves (by default save.sav, whole) and ends."""
        shutil.rmtree(os.path.join(self.here, 'saves'), ignore_errors=True)
        status, lines = self.play(image=self.steps_game('first', steps))
        self.assertEqual(status, 0, lines)
        return os.path.join(self.here, 'saves', 'wiiu', 'save')

    def next_start(self):
        """A game that ends at once: what the next start leaves."""
        status, lines = self.play(image=self.steps_game('nothing', [('exit',)]))
        self.assertEqual(status, 0, lines)

    def saved(self, saves, name='save.sav'):
        with open(os.path.join(saves, *name.split('/')), 'rb') as f:
            return f.read()

    def test_a_failed_write_and_the_game_leaving_by_itself_keep_the_old_save(self):
        saves = self.start_with()
        # room for the copy, not for the longer new one; the game doesn't close the file before it leaves
        image = self.steps_game('full and gone', [('open', 'save.sav'), ('write', 'longer'), ('say', 'written'), ('exit',)])
        status, lines = self.play(image=image, RECOMP_TEST_DISK_FULL=str(len(WHOLE)))
        self.assertIn('[info] the game ended itself (5)', lines)
        self.assertEqual(self.saved(saves), WHOLE, lines)
        self.next_start()
        self.assertEqual(self.saved(saves), WHOLE)

    def test_a_game_whose_threads_all_wait_for_good_counts_as_cut_off(self):
        saves = self.start_with()
        image = self.steps_game('stuck', [('open', 'save.sav'), ('write', 'part'), ('say', 'half saved'), ('stuck',)])
        status, lines = self.play(image=image)
        self.assertTrue(any('half saved' in line for line in lines), lines)
        self.assertEqual(self.saved(saves), WHOLE, lines)

    def test_a_pause_does_not_count_as_quiet_time(self):
        # 0.9 s played between removing and writing anew, half a second paused in it; quiet time 1.5 s: without the
        # pause's stop the clock would pass 1.5 s, the removed save would be forgotten and nothing left after the cut.
        saves = self.start_with()
        image = self.steps_game('pauser', [('remove', 'save.sav'), ('say', 'removed'), ('sleep', 0.9), ('open', 'save.sav'),
                                           ('write', 'part'), ('say', 'half saved'), ('for ever',)])
        status, lines = self.play('--pause=0.4', '--seconds=4', image=image, RECOMP_TEST_QUIET='1500')
        self.assertIn('paused: stood still', lines)
        self.assertTrue(any('half saved' in line for line in lines), lines)
        notices = [line for line in lines if line.startswith('[notice]')]
        self.assertEqual(len(notices), 1, lines)
        self.assertRegex(notices[0], 'The save from before that was kept')
        self.assertEqual(self.saved(saves), WHOLE, lines)

    def test_a_save_removed_under_another_spelling_and_written_whole(self):
        saves = self.start_with()
        # long after the quiet time the game is cut off: the whole new save stays, now and at the next start
        image = self.steps_game('speller', [('remove', 'SAVE.sav'), ('open', 'save.sav'), ('write', 'longer'), ('close',),
                                            ('say', 'closed'), ('for ever',)])
        status, lines = self.play('--seconds=2', image=image, RECOMP_TEST_QUIET='300')
        self.assertIn('stop: 0', lines)
        self.assertEqual(self.saved(saves), LONGER, lines)
        self.next_start()
        self.assertEqual(self.saved(saves), LONGER)
        self.assertFalse(os.path.exists(os.path.join(os.path.dirname(saves), 'unfinished', 'save', 'SAVE.sav')))

    def test_a_folder_renamed_into_the_place_of_a_removed_one(self):
        image = self.steps_game('swapper', [('mkdir', 'e'), ('open', 'e/a'), ('write', 'longer'), ('close',), ('remove', 'd/a'),
                                            ('remove', 'd'), ('rename', 'e', 'd'), ('say', 'renamed'), ('for ever',)])
        for quiet in ('300', '10000'):                           # cut off long after it, and within the quiet time
            with self.subTest(quiet=quiet):
                saves = self.start_with([('mkdir', 'd'), ('open', 'd/a'), ('write', 'whole'), ('close',), ('exit',)])
                status, lines = self.play('--seconds=2', image=image, RECOMP_TEST_QUIET=quiet)
                self.assertTrue(any('renamed 0' in line for line in lines), lines)
                self.assertEqual(self.saved(saves, 'd/a'), LONGER, lines)
                self.assertFalse(os.path.exists(os.path.join(saves, 'e')))
                self.next_start()
                self.assertEqual(self.saved(saves, 'd/a'), LONGER)

    @unittest.skipUnless(game.WINDOWS, 'only Windows refuses to remove a file another program has open')
    def test_a_copy_that_cannot_be_removed_does_not_come_back(self):
        saves = self.start_with()
        copy = os.path.join(os.path.dirname(saves), 'unfinished', 'save', 'save.sav')
        image = self.steps_game('held', [('open', 'save.sav'), ('write', 'longer'), ('say', 'half saved'), ('sleep', 1.5),
                                         ('close',), ('say', 'closed'), ('sleep', 0.3), ('exit',)])
        held = []
        with subprocess.Popen([self.hub, self.library, image, os.path.join(self.here, 'saves')], stdout=subprocess.PIPE, text=True) as hub:
            for line in hub.stdout:
                if 'half saved' in line and not held:
                    held.append(open(copy, 'rb'))                # (as a backup program or a virus scanner may)
        try:
            self.assertEqual(hub.returncode, 0)
            self.assertEqual(self.saved(saves), LONGER)
        finally:
            for f in held:
                f.close()
        self.next_start()                                        # the copy is let go now: it is removed, not put back
        self.assertEqual(self.saved(saves), LONGER)
        self.assertFalse(os.path.exists(copy))

    def test_a_save_removed_on_purpose_stays_removed_when_the_program_is_killed_later(self):
        # The game removes its save and asks for nothing more. After the quiet time the removed file is forgotten
        # even without another file request (the works' thread settles when it has nothing to do), so a program
        # killed afterwards doesn't find the copy at the next start and put the deleted save back.
        saves = self.start_with()
        copy = os.path.join(os.path.dirname(saves), 'unfinished', 'save', 'save.sav')
        image = self.steps_game('deleter', [('remove', 'save.sav'), ('say', 'removed'), ('for ever',)])
        with subprocess.Popen([self.hub, self.library, image, os.path.join(self.here, 'saves'), '--seconds=30'], stdout=subprocess.PIPE,
                              text=True, env={**os.environ, 'RECOMP_TEST_QUIET': '300'}) as hub:
            for line in hub.stdout:
                if 'removed' in line:
                    self.assertIn('removed 0', line)
                    break
            time.sleep(2.5)                                      # (quiet time 0.3 s, the idle step 1 s)
            hub.kill()
        self.assertFalse(os.path.exists(copy))
        self.next_start()
        self.assertFalse(os.path.exists(os.path.join(saves, 'save.sav')))

    def test_an_open_file_is_neither_removed_nor_renamed(self):
        # (Windows refuses it anyway; on Linux the game's writes would go on into the copy set aside or a moved file)
        saves = self.start_with()
        image = self.steps_game('holder', [('mkdir', 'd'), ('open', 'save.sav'), ('write', 'longer'), ('remove', 'save.sav'), ('say', 'removed'),
                                           ('rename', 'save.sav', 'other.sav'), ('say', 'renamed'), ('close',), ('open', 'd/a'),
                                           ('write', 'part'), ('rename', 'd', 'e'), ('say', 'folder renamed'), ('remove', 'd/a'),
                                           ('say', 'inside removed'), ('close',), ('exit',)])
        status, lines = self.play(image=image)
        self.assertEqual(status, 0, lines)
        for words in ('removed', 'renamed', 'folder renamed', 'inside removed'):
            self.assertTrue(any(re.search(rf'\] {words} -\d+$', line) for line in lines), (words, lines))
        self.assertEqual(self.saved(saves), LONGER, lines)
        self.assertEqual(self.saved(saves, 'd/a'), PART)
        self.assertFalse(os.path.exists(os.path.join(saves, 'other.sav')))
        self.assertFalse(os.path.exists(os.path.join(saves, 'e')))

    def test_stopped_while_paused(self):
        status, lines = self.play('--stop-paused=1')
        self.assertEqual(status, 0, lines)
        self.assertIn('[info] the game ended itself (5)', lines)

    def test_every_button_and_direction(self):
        # what the host's pad has -> what the GamePad says: the buttons by where they lie, then the sticks and triggers
        buttons = {0x0001: 0x0200, 0x0002: 0x0100, 0x0004: 0x0800, 0x0008: 0x0400, 0x0010: 0x0008, 0x0020: 0x0004, 0x0040: 0x40000,
                   0x0080: 0x20000, 0x0100: 0x0020, 0x0200: 0x0010, 0x0400: 0x0002, 0x1000: 0x4000, 0x2000: 0x8000, 0x4000: 0x1000, 0x8000: 0x2000}
        pads = [(f'{host:#x}', pad) for host, pad in buttons.items()]
        for place, low, high in ((1, 0x40000000, 0x20000000), (2, 0x08000000, 0x10000000), (3, 0x04000000, 0x02000000), (4, 0x00800000, 0x01000000)):
            pads += [('0,' * place + str(way), pad) for way, pad in ((-32768, low), (32767, high))]
        pads += [('0,0,0,0,0,255', 0x80), ('0,0,0,0,0,0,255', 0x40)]
        status, lines = self.play('--each=1:' + ';'.join(pad for pad, _ in pads), '--seconds=1')
        self.assertEqual(status, 0, lines)
        said = [line.split('] ', 2)[-1] for line in lines if '[OSConsole] pressed' in line or '[OSConsole] released' in line]
        self.assertEqual(said, [f'{what} {pad:x}' for _, pad in pads for what in ('pressed', 'released')])

    def test_a_game_that_never_waits_sees_each_press(self):
        with open(os.path.join(self.here, 'restless.rpx'), 'wb') as out:
            out.write(game_file(restless=True))
        build_cafe_game.main([os.path.join(self.here, 'restless.rpx'), '--out', os.path.join(self.here, 'restless')])
        status, lines = self.play('--each=1:0x1000;0x2000;0x4000;0x8000;0x0001;0x0002', '--seconds=1', image=os.path.join(self.here, 'restless', 'cafe_image.bin'))
        self.assertEqual(status, 0, lines)
        said = [line.split('] ', 2)[-1] for line in lines if '[OSConsole] pressed' in line]
        self.assertEqual(said, ['pressed 4000', 'pressed 8000', 'pressed 1000', 'pressed 2000', 'pressed 200', 'pressed 100'], lines)

    def test_stopped_before_it_began(self):
        status, lines = self.play('--stop-early=before')
        self.assertEqual(status, 0, lines)
        self.assertEqual([line for line in lines if line.startswith(('stop', 'pictures', '[info]'))], ['stop: 0', 'pictures: 0, last 0 x 0'])

    def test_stopped_while_it_is_being_loaded(self):
        for _ in range(3):
            status, lines = self.play('--stop-early=loading')
            self.assertEqual(status, 0, lines)
            self.assertIn('[info] the game ended itself (5)', lines)     # (it was told, and left: not ended by force)

    def built(self, name, content):
        """Builds a made-up game; its image."""
        with open(os.path.join(self.here, name + '.rpx'), 'wb') as out:
            out.write(content)
        build_cafe_game.main([os.path.join(self.here, name + '.rpx'), '--out', os.path.join(self.here, name)])
        return os.path.join(self.here, name, 'cafe_image.bin')

    def test_small_functions_and_the_way_to_the_menu(self):
        status, lines = self.play(image=self.built('small things', small_things_game_file()))
        self.assertEqual(status, 0, lines)
        said = [line.split('] ', 2)[-1] for line in lines if '[OSConsole]' in line]
        self.assertEqual(said, ['turned 4030201', 'nonsense ffdffff7', 'known 0', 'menu 0', 'menu 0', 'left 0'], lines)

    def test_a_function_that_is_missing(self):
        for compiled in '10':
            with self.subTest(compiled=compiled):
                status, lines = self.play(f'--set=compiled={compiled}', image=self.built('calls it', missing_function_game_file(True)))
                self.assertEqual(status, 1, lines)
                told = [line for line in lines if line.startswith('[notice]')]
                self.assertEqual(len(told), 1, lines)
                self.assertIn("This game uses NoConsoleHasThis of the console's coreinit library, which RecompArch doesn't have yet.", told[0])
                self.assertFalse(any('went on' in line for line in lines), lines)
                status, lines = self.play(f'--set=compiled={compiled}', image=self.built("doesn't call it", missing_function_game_file(False)))
                self.assertEqual(status, 0, lines)
                self.assertTrue(any('went on' in line for line in lines), lines)

    def test_the_first_threads_find_the_small_data(self):
        with open(os.path.join(self.here, 'small.rpx'), 'wb') as out:
            out.write(small_data_game_file())
        build_cafe_game.main([os.path.join(self.here, 'small.rpx'), '--out', os.path.join(self.here, 'small')])
        for options in ((), ('--set=cores=side',), ('--set=compiled=0',)):
            with self.subTest(options=options):
                status, lines = self.play(*options, image=os.path.join(self.here, 'small', 'cafe_image.bin'))
                self.assertEqual(status, 0, lines)
                # (the program's data is linked to 0x10000000, tools/rpx.py)
                self.assertEqual(sorted(line.split('] ', 2)[-1] for line in lines if '[OSConsole]' in line),
                                 sorted(f'{who}: 10008000 10009000' for who in ('main 1', 'thread 0', 'thread 1', 'thread 2', 'freed 0', 'freed 1', 'freed 2')), lines)

    def test_why_a_game_failed_is_said(self):
        with open(os.path.join(self.here, 'fails.rpx'), 'wb') as out:
            out.write(failing_game_file())
        build_cafe_game.main([os.path.join(self.here, 'fails.rpx'), '--out', os.path.join(self.here, 'fails')])
        status, lines = self.play(image=os.path.join(self.here, 'fails', 'cafe_image.bin'))
        self.assertEqual(status, 1, lines)
        told = [line for line in lines if line.startswith('[notice]')]
        self.assertEqual(len(told), 1, lines)
        self.assertRegex(told[0], 'The game stopped: .*no way to go on')

    def test_code_of_another_version_is_refused(self):
        other = os.path.join(self.here, 'other')
        os.makedirs(other)
        shutil.copy(self.image, other)
        source = os.path.join(other, 'other.cpp')
        with open(source, 'w', encoding='utf-8') as f:
            f.write('#ifdef _WIN32\n#define OUT extern "C" __declspec(dllexport)\n#else\n#define OUT extern "C"\n#endif\n'
                    'static unsigned s_none[256];          // version 0 of everything\n'
                    'OUT void* RecompGame_Init(void*) { return s_none; }\nOUT void* CafeGame_Tables() { return s_none; }\n')
        subprocess.run([*game.CXX, '-shared', *([] if game.WINDOWS else ['-fPIC']), '-o',
                        os.path.join(other, 'cafe_code.dll' if game.WINDOWS else 'cafe_code.so'), source], check=True)
        status, lines = self.play(image=os.path.join(other, 'cafe_image.bin'))
        self.assertEqual((status, lines[-1]), (1, "not opened: The game's code was built for another version of RecompArch. Build the game again."))

    def test_what_is_missing_is_said(self):
        status, lines = self.play(image=os.path.join(self.here, 'cafe_image.bin'))
        self.assertEqual((status, lines[-1]), (1, 'not opened: cafe_image.bin is missing: build the game again'))
        lone = os.path.join(self.here, 'lone')
        os.makedirs(lone)
        with open(self.image, 'rb') as f, open(os.path.join(lone, 'cafe_image.bin'), 'wb') as out:
            out.write(f.read())
        status, lines = self.play(image=os.path.join(lone, 'cafe_image.bin'))
        self.assertEqual(status, 1)
        self.assertRegex(lines[-1], r"not opened: The game's code \(.*\) can't be loaded\. Build the game again\.")


if __name__ == '__main__':
    unittest.main()
