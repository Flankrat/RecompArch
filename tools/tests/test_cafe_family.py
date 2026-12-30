# SPDX-License-Identifier: GPL-3.0-or-later
"""The Wii U as the program sees it: runtime/cafe built as the family library, a made-up game built by
tools/build_cafe_game.py into a folder, both played by a made-up hub (tools/cafe_test/family_main.cpp). The game
writes on both screens until it is told to leave, and says which buttons it was given. A second one saves, and
is ended or ends itself in the middle of it.

  python -m unittest discover -s tools/tests -p test_cafe_family.py -v
"""
import concurrent.futures
import glob
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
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


def game_file(slow=False, restless=False, tidy=False):
    """slow: when it is asked to save, it takes three seconds. restless: it draws one picture after the other, without a pause.
    tidy: told to end, it takes 2.2 seconds to give back what it has."""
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
    if tidy:
        a.code(m.li(3, 0), m.lis(4, 0x827))
        a.call('OSSleepTicks')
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
    a.enter('main', 31, 30)
    a.code(m.mr(31, 3), m.mr(30, 4))
    a.label('next argument')
    a.code(m.lwz(4, 0, 30), m.addi(30, 30, 4))
    a.address(3, 'argument')
    a.call('OSReport')
    a.code(m.addic_(31, 31, -1))
    a.jump(m.bne, 'next argument')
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


def calls_game_file(calls, before=None, **data):
    """Calls the given functions in turn and says what each answers: (library, name, argument...); an argument is a number,
    the name of a data item or '*', the file that is open. Also ('put', item, offset, other item): the other's address is
    written there; ('hex', item): says its first word; ('say', item): says its text; name with a '*' before it: says the
    word that the answer points at. data: item=its bytes or text; before(program): writes functions of the game's own, whose
    labels can be arguments too."""
    a = game.Assembler()
    for name, content in {'client a': b'\0' * 0x1700, 'block a': b'\0' * 0xA80, 'file a': b'\0' * 4, **data}.items():
        a.data(name, content, 64)
    a.data('says', '%s %x\n')
    a.data('line', '%s\n')
    for name in {call[1].lstrip('*') for call in calls}:
        a.data('name ' + name, name)

    def say(name):                               # and r5
        a.address(3, 'says')
        a.address(4, 'name ' + name)
        a.call('OSReport')
    if before:
        before(a)
    a.enter('main')
    a.call('FSInit')
    a.address(3, 'client a')
    a.code(m.li(4, 0))
    a.call('FSAddClient')
    a.address(3, 'block a')
    a.call('FSInitCmdBlock')
    for library, name, *arguments in calls:
        if library == 'put':
            a.address(3, name, arguments[0])
            a.address(4, arguments[1])
            a.code(m.stw(4, 0, 3))
        elif library == 'hex':
            a.address(5, name)
            a.code(m.lwz(5, 0, 5))
            say(name)
        elif library == 'say':
            a.address(3, 'line')
            a.address(4, name)
            a.call('OSReport')
        else:
            for register, value in enumerate(arguments, 3):
                if value == '*':
                    a.address(register, 'file a')
                    a.code(m.lwz(register, 0, register))
                elif isinstance(value, str):
                    a.address(register, value)
                else:
                    a.code(m.lis(register, value >> 16), m.ori(register, register, value & 0xFFFF))
            a.call(name.lstrip('*'), library)
            a.code(m.lwz(5, 0, 3) if name.startswith('*') else m.mr(5, 3))
            say(name.lstrip('*'))
    a.code(m.li(3, 5))
    a.call('exit')
    a.leave()
    a.file.entry = m.TEXT + a.labels['main']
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
    ('mkdir', d) ('open', f) for 'w' ('edit', f) for 'r+' ('write', 'whole'|'longer'|'part') ('close',) ('remove', f) ('rename', f, g)
    ('first',): goes to the file's first byte; ('look', f): opens it a second time, for reading; ('look away',): closes that;
    ('say', words): says them and the last answer; ('sleep', seconds); ('exit',): ends itself;
    ('fail',): ends with an error of its own; ('stuck',): its only thread waits for good; ('for ever',): never listens to being told to leave."""
    a = game.Assembler()
    a.data('client a', b'\0' * 0x1700, 64)
    a.data('block a', b'\0' * 0xA80, 64)
    a.data('file a', b'\0' * 4)
    a.data('file read', b'\0' * 4)
    a.data('reads', 'r')
    for name, content in CONTENTS.items():
        a.data(name, content, 64)
    a.data('mode', 'w')
    a.data('edits', 'r+')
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
        elif kind == 'edit':
            file_call(a, 'FSOpenFile', 'a', text(at[0]), 'edits', 'file a')
        elif kind == 'look':
            file_call(a, 'FSOpenFile', 'a', text(at[0]), 'reads', 'file read')
        elif kind == 'look away':
            a.address(3, 'client a')
            a.address(4, 'block a')
            a.address(5, 'file read')
            a.code(m.lwz(5, 0, 5), m.li(6, 0))
            a.call('FSCloseFile')
        elif kind == 'first':
            file_call(a, 'FSSetPosFile', 'a', '*', 0)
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
        elif kind == 'fail':
            a.address(3, text('no way to go on'))
            a.call('OSFatal')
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


BLOCK = 0x10000
TIRELESS = {'save.sav': 8 * BLOCK, 'again.sav': 2 * BLOCK, 'open.sav': BLOCK}


def tireless_game_file(listens):
    """Saves all the time, each time another number all over: a file written anew in eight pieces, one that is removed
    first, and one that stays open. listens: leaves when it is told to."""
    a = game.Assembler()
    for client in 'ab':
        a.data('client ' + client, b'\0' * 0x1700, 64)
        a.data('block ' + client, b'\0' * 0xA80, 64)
        a.data('file ' + client, b'\0' * 4)
    a.data('numbers', b'\0' * BLOCK, 64)
    for name in TIRELESS:
        a.data('at ' + name, '/vol/save/' + name)
    a.data('mode', 'w')
    a.data('edits', 'r+')
    a.data('going', 'going\n')
    a.label('nothing to save')
    a.code(m.BLR)
    a.enter('main', 31)
    if listens:
        a.address(3, 'nothing to save')
        a.call('ProcUIInit', 'proc_ui')
    a.call('FSInit')
    for client in 'ab':
        a.address(3, 'client ' + client)
        a.code(m.li(4, 0))
        a.call('FSAddClient')
        a.address(3, 'block ' + client)
        a.call('FSInitCmdBlock')

    def write(client, times=1):
        for _ in range(times):
            file_call(a, 'FSWriteFile', client, 'numbers', 1, BLOCK, '*', 0)

    file_call(a, 'FSOpenFile', 'b', 'at open.sav', 'mode', 'file b')
    write('b')
    file_call(a, 'FSCloseFile', 'b', '*')
    file_call(a, 'FSOpenFile', 'b', 'at open.sav', 'edits', 'file b')
    a.code(m.li(31, 0))
    a.label('again')
    a.code(m.addi(31, 31, 1))
    a.address(4, 'numbers', -4)
    a.code(m.li(5, BLOCK // 4), m.mtctr(5), m.stwu(31, 4, 4), m.bdnz(-4))
    file_call(a, 'FSOpenFile', 'a', 'at save.sav', 'mode', 'file a')
    write('a', 8)
    file_call(a, 'FSCloseFile', 'a', '*')
    file_call(a, 'FSRemove', 'a', 'at again.sav')
    file_call(a, 'FSOpenFile', 'a', 'at again.sav', 'mode', 'file a')
    write('a', 2)
    file_call(a, 'FSCloseFile', 'a', '*')
    file_call(a, 'FSSetPosFile', 'b', '*', 0)
    write('b')
    a.code(m.cmpwi(31, 1))
    a.jump(m.bne, 'said')
    a.address(3, 'going')
    a.call('OSReport')
    a.label('said')
    if listens:
        a.code(m.li(3, 1))
        a.call('ProcUIProcessMessages', 'proc_ui')
        a.code(m.cmpwi(3, EXIT))
        a.jump(m.beq, 'leave')
        a.code(m.cmpwi(3, RELEASING))
        a.jump(m.bne, 'again')
        a.call('ProcUIDrawDoneRelease', 'proc_ui')
    a.jump(m.b, 'again')
    a.label('leave')
    a.code(m.li(3, 5))
    a.call('exit')
    a.leave()
    a.file.entry = m.TEXT + a.labels['main']
    return a.build()


def hanging_game_file(interrupts):
    """Never does anything again; interrupts: whether it still lets the console interrupt it."""
    a = game.Assembler()
    a.data('hangs', 'hangs\n')
    a.enter('main')
    a.address(3, 'hangs')
    a.call('OSReport')
    if not interrupts:
        a.call('OSDisableInterrupts')
    a.code(m.b(0))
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
                   *game.platform_sources()]
        objects = game.compile_all(sources, cls.here, extra=shared)
        cls.library = os.path.join(cls.here, 'recomparch_wiiu.dll')
        subprocess.run([*game.CXX, '-shared', '-o', cls.library, *objects, *(['-luser32'] if game.WINDOWS else []), *game.LIBRARIES], check=True)
        cls.hub = os.path.join(cls.here, 'hub.exe')
        subprocess.run([*game.CXX, '-std=c++20', *([] if game.WINDOWS else ['-pthread']), '-o', cls.hub,
                        os.path.join(game.ROOT, 'tools', 'cafe_test', 'family_main.cpp'), *([] if game.WINDOWS else ['-ldl'])], check=True)

    def play(self, *options, image=None, **environment):
        done = subprocess.run([self.hub, self.library, image or self.image, os.path.join(self.here, 'saves'), *options],
                              capture_output=True, encoding='utf-8', timeout=120, env={**os.environ, **environment})
        lines = [line for line in done.stdout.splitlines() if not line.startswith('[debug]')]
        return done.returncode, lines

    def quickest(self, limit, play):
        """What play() -> lines says when its Stop was through in less than `limit` seconds. A busy PC makes a Stop longer, never shorter: so one of a
        few has to be in time, and one that waits too long by itself never is."""
        times = []
        for _ in range(6):
            lines = play()
            times += [float(line.split()[2]) for line in lines if line.startswith('it took ')]
            if times[-1] < limit and 'stop: 0' in lines:
                return lines
        self.fail(f'each Stop took longer than {limit} s: {times}, {lines}')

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
        status, lines = self.play('--seconds=1', '--set=display=gamepad')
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
        if os.path.basename(os.path.dirname(file)) == 'code':
            with open(os.path.join(os.path.dirname(file), 'cos.xml'), 'w', encoding='ascii') as out:
                out.write('<app><argstr type="string" length="4096">game.rpx --one' + ' x' * 50 + '</argstr></app>')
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
                    status, lines = self.play(f'--code={library}', f'--set=compiled={compiled}', '--set=display=gamepad',
                                              '--touch=1:0.5,-0.5;-1,1', '--seconds=2', image=file)
                    self.assertEqual(status, 0, lines)
                    said = [line.split('] ', 2)[-1] for line in lines if '[OSConsole]' in line]
                    # (the console's program gets 32 words at most, its name among them)
                    called = ['program.rpx'] if picked == 'rom.bin' else ['game.rpx', '--one', *'x' * 30]
                    self.assertEqual([line[7:] for line in said if line.startswith('called ')], called, lines)
                    places = [line for line in said if not line.startswith(('at ', 'called '))]
                    self.assertEqual(places, [f'content: from {name}', 'touched bbc0000 4990001', 'touched 0 0', 'touched 5c0000 f6c0001', 'touched 0 0'], lines)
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
            status, lines = self.play(f'--code={library}', '--set=display=tv', '--touch=1:0.5,-0.5', '--seconds=2', image=file)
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
        status, lines = self.play('--then-set=1:display=gamepad', '--seconds=2')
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
        self.assertEqual(sorted(os.listdir(os.path.dirname(saves))), ['mlc', 'save', 'sdcard'])
        return lines

    def test_a_save_cut_off_goes_back_to_the_one_before(self):
        for removes in ((), ('save', 'short')):                  # (removed first: many games write a save anew that way)
            with self.subTest(removes=removes):
                image, saves = self.saving_game('stubborn', ends=False, removes=removes)
                lines = self.cut_off(image, saves, 'The save from before that was kept')
                self.assertTrue(any('half saved' in line for line in lines), lines)
                self.check_saves(saves, save=OLD, short=NEW)

    def test_saves_do_not_wait_for_a_busy_graphics_card(self):
        # Giving back the graphics takes 20 seconds here, and the program is ended when Stop answers. What there is to do for the
        # saves is done by then: the half one is gone, the old one back, and the player knows
        def took(lines):
            return float(next(line for line in lines if line.startswith('it took')).split()[2])
        slow = {'RECOMP_TEST_SLOW_GRAPHICS': '20000'}
        image, saves = self.saving_game('stubborn card', ends=False, removes=('save', 'short'))
        # (stopped as soon as the half one is there: after a fixed time a busy PC would not have got to it yet)
        status, lines = self.play('--after=half saved:0', '--ends-at-stop', image=image, **slow)
        self.assertEqual(status, 0, lines)
        self.assertTrue(any('half saved' in line for line in lines), lines)
        self.assertIn('stop: 0', lines)
        self.assertTrue([line for line in lines if line.startswith('[notice]') and 'The save from before that was kept' in line], lines)
        self.assertEqual(sorted(os.listdir(os.path.dirname(saves))), ['mlc', 'save', 'sdcard'])
        self.check_saves(saves, save=OLD, short=NEW)
        self.assertLess(took(lines), 15, lines)
        # a game that leaves by itself doesn't keep the player waiting for the card either
        lines = self.quickest(3, lambda: self.play('--seconds=1', '--ends-at-stop', **slow)[1])
        self.assertIn('stop: 0', lines)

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
        self.assertEqual(sorted(os.listdir(os.path.dirname(saves))), ['mlc', 'save', 'sdcard'])

    def test_a_removed_save_when_the_program_itself_is_ended(self):
        self.test_a_save_when_the_program_itself_is_ended(('save', 'short'))

    def test_a_save_when_the_program_itself_is_ended(self, removes=()):
        image, saves = self.saving_game('stubborn too', ends=False, removes=removes)
        with subprocess.Popen([self.hub, self.library, image, os.path.join(self.here, 'saves')], stdout=subprocess.PIPE, text=True) as hub:
            for line in hub.stdout:
                if 'half saved' in line:
                    break
            hub.kill()
        # (nobody was there to tidy up, and nobody has to: the half ones never had the saves' names)
        self.check_saves(saves, save=OLD, short=NEW)
        half = os.path.join(os.path.dirname(saves), 'unfinished')
        with open(os.path.join(half, 'save', 'save.sav'), 'rb') as f:
            self.assertEqual(f.read(), NEW)
        # the start itself throws them away, not only the end
        with subprocess.Popen([self.hub, self.library, self.steps_game('idle', [('say', 'plays'), ('for ever',)]), os.path.join(self.here, 'saves')], stdout=subprocess.PIPE, text=True) as hub:
            for line in hub.stdout:
                if 'plays' in line:
                    break
            there = os.path.exists(half)
            hub.kill()
        self.assertFalse(there)
        self.check_saves(saves, save=OLD, short=NEW)

    def test_a_program_that_saves_all_the_time(self):
        # Stopped and killed at any moment, by a host that ends its process as main.cpp does: each file is whole, always.
        seed = random.randrange(1 << 30)

        def rounds(listens, compiled):
            chance = random.Random(seed + 2 * listens + compiled)
            place = os.path.join(self.here, f'tireless saves {listens} {compiled}')
            saves = os.path.join(place, 'wiiu', 'save')
            image = os.path.join(self.here, f'tireless {listens}', 'cafe_image.bin')
            command = [self.hub, self.library, image, place, '--ends-like-main', f'--set=compiled={compiled}']

            def look(what):
                what = (what, listens, compiled, seed)
                self.assertEqual(sorted(os.listdir(saves)), sorted(TIRELESS), what)
                for name, size in TIRELESS.items():
                    with open(os.path.join(saves, name), 'rb') as f:
                        content = f.read()
                    self.assertEqual(len(content), size, (name, *what))
                    self.assertTrue(content == content[:4] * (size // 4), (name, *what))

            def stopped(*options, **environment):
                done = subprocess.run([*command, *options], capture_output=True, text=True, timeout=120, env={**os.environ, **environment})
                self.assertEqual(done.returncode, 0, (done.stdout, seed))
                look(options)
                if '--stop-early=before' not in options:         # (then no game began, and nothing was tidied up)
                    self.assertFalse(os.path.exists(os.path.join(place, 'wiiu', 'unfinished')), options)
                return done.stdout

            self.assertIn('going', stopped('--seconds=3'))
            for _ in range(7):
                stopped(f'--seconds={chance.uniform(0.05, 1.5):.3f}')
                with subprocess.Popen(command, stdout=subprocess.DEVNULL) as hub:
                    time.sleep(chance.uniform(0.05, 1.5))
                    hub.kill()
                look('killed')
            for when in ('before', 'loading'):                   # (straight after a reset)
                stopped('--stop-early=' + when)
            self.assertIn('could not save', stopped('--seconds=1', RECOMP_TEST_DISK_FULL=str(3 * BLOCK)))
        for listens in (0, 1):
            with open(os.path.join(self.here, f'tireless {listens}.rpx'), 'wb') as out:
                out.write(tireless_game_file(listens))
            build_cafe_game.main([os.path.join(self.here, f'tireless {listens}.rpx'), '--out', os.path.join(self.here, f'tireless {listens}')])
        with concurrent.futures.ThreadPoolExecutor(4) as pool:
            for one in [pool.submit(rounds, listens, compiled) for listens in (0, 1) for compiled in (0, 1)]:
                one.result()

    def test_a_program_that_hangs_is_ended(self):
        for interrupts in (True, False):
            name = f'hangs {interrupts}'
            with open(os.path.join(self.here, name + '.rpx'), 'wb') as out:
                out.write(hanging_game_file(interrupts))
            build_cafe_game.main([os.path.join(self.here, name + '.rpx'), '--out', os.path.join(self.here, name)])
            for compiled in '01':
                with self.subTest(interrupts=interrupts, compiled=compiled):
                    lines = self.quickest(5, lambda: self.play('--after=hangs:0.2', f'--set=compiled={compiled}', image=os.path.join(self.here, name, 'cafe_image.bin'))[1])
                    self.assertTrue(any(line.endswith('hangs') for line in lines), lines)
                    self.assertIn('[info] the game was ended: it did not leave by itself', lines)

    def test_a_save_that_stays_open_takes_its_place_all_the_same(self):
        saves = self.start_with()
        new = PART + WHOLE[len(PART):]
        image = self.steps_game('keeper', [('edit', 'save.sav'), ('write', 'part'), ('say', 'written'), ('for ever',)])

        def killed(image, wait):
            with subprocess.Popen([self.hub, self.library, image, os.path.join(self.here, 'saves')], stdout=subprocess.PIPE, text=True) as hub:
                for line in hub.stdout:
                    if 'written' in line:
                        break
                time.sleep(wait)
                hub.kill()
        for wait, content in ((0.5, WHOLE), (8, new)):           # (every five seconds)
            killed(image, wait)
            self.assertEqual(self.saved(saves), content, wait)
        # begun anew and never closed: after eight seconds if there was none before
        for what in ('part', 'longer'):
            killed(self.steps_game('never closed ' + what, [('open', 'save.sav'), ('write', what), ('open', 'new.sav'), ('write', what),
                                                            ('say', 'written'), ('for ever',)]), 11)
            self.assertEqual(self.saved(saves), new)
            self.assertEqual(self.saved(saves, 'new.sav'), CONTENTS[what])
            os.remove(os.path.join(saves, 'new.sav'))
        # and once more when it is stopped, which cuts nothing off here

        def play():
            self.start_with()
            status, lines = self.play('--after=written:0.2', image=image)
            self.assertEqual(status, 0 if 'stop: 0' in lines else 1, lines)
            return lines
        self.quickest(5, play)
        self.assertEqual(self.saved(saves), new)

    def watched(self, saves, image, until, name='save.sav', **environment):
        """Plays a game until it says so and longer, and ends its process: each different content its save had meanwhile, and what was told."""
        seen, lines = [], []
        with subprocess.Popen([self.hub, self.library, image, os.path.join(self.here, 'saves')], stdout=subprocess.PIPE, encoding='utf-8', env={**os.environ, **environment}) as hub:
            def listen():
                lines.extend(iter(hub.stdout.readline, ''))
            ear = threading.Thread(target=listen)
            ear.start()
            try:
                until(lines, seen, lambda: seen.append(self.saved(saves, name)) if not seen or seen[-1] != self.saved(saves, name) else None)
            finally:
                hub.kill()
                ear.join()
        return seen, lines

    def test_a_save_in_pieces_after_a_long_rest(self):
        # A file that stays open, and rested for so long that every waiting time is over: the next save's first piece must not go in alone
        whole = LONGER + PART * 2

        def until(lines, seen, look):
            end = time.monotonic() + 60
            while time.monotonic() < end and not any('all of it' in line for line in lines):
                look()
                time.sleep(0.002)
            time.sleep(2.5)                                      # (it rests again: now it goes in)
            look()
        for begin, before in ((('edit', 'save.sav'), PART + WHOLE[len(PART):]), (('open', 'save.sav'), None)):
            for reads in ((), (('look', 'save.sav'),)):
                with self.subTest(begin=begin[0], reads=reads):
                    saves = self.start_with()
                    image = self.steps_game(f'rests {begin[0]} {len(reads)}', [
                        begin, ('write', 'part'), *reads, ('sleep', 7), ('first',), ('write', 'longer'), ('sleep', 0.15), ('write', 'part'), ('sleep', 0.15), ('write', 'part'),
                        ('say', 'all of it'), ('for ever',)])
                    seen, lines = self.watched(saves, image, until)
                    self.assertTrue(any('all of it' in line for line in lines), lines)
                    self.assertEqual(seen, [WHOLE] if before is None else [WHOLE, before, whole])     # (one begun anew waits for half a minute)

    def test_stopped_in_a_save_with_many_short_rests(self):
        # each rest is short, all of them together are longer than Stop waits; anew, removed first, and with a reader beside it
        rests = [step for _ in range(80) for step in (('sleep', 0.05),)]
        for name, begin in (('anew', [('open', 'save.sav')]), ('removed', [('remove', 'save.sav'), ('open', 'save.sav')]), ('read too', [('open', 'save.sav'), ('look', 'save.sav')])):
            with self.subTest(name=name):
                saves = self.start_with()
                image = self.steps_game('short rests ' + name, [*begin, ('write', 'longer'), ('say', 'half saved'), *rests, ('write', 'longer'), ('close',), ('say', 'saved'), ('for ever',)])
                status, lines = self.play('--after=half saved:0.5', image=image)
                self.assertTrue(any('half saved' in line for line in lines), lines)
                self.assertFalse(any(line.endswith('saved 0') and 'half' not in line for line in lines), lines)
                self.assertEqual(self.saved(saves), WHOLE, lines)
                self.assertEqual(os.listdir(saves), ['save.sav'])
                self.assertRegex(''.join(line for line in lines if line.startswith('[notice]')), 'The save from before that was kept')

    def test_stopped_between_removing_a_save_and_writing_it_anew(self):
        saves = self.start_with([('open', 'save.sav'), ('write', 'whole'), ('close',), ('open', 'other.sav'), ('write', 'part'), ('close',), ('exit',)])
        # (the quiet time is over long before the end: but another file in the same folder is still being written)
        image = self.steps_game('between', [('remove', 'save.sav'), ('open', 'other.sav'), ('write', 'longer'), ('say', 'removed'), *[('sleep', 0.05)] * 80, ('close',), ('for ever',)])
        for quiet in ('10000', '300'):
            with self.subTest(quiet=quiet):
                status, lines = self.play('--after=removed:1', image=image, RECOMP_TEST_QUIET=quiet)
                self.assertTrue(any('removed' in line for line in lines), lines)
                self.assertEqual((self.saved(saves), self.saved(saves, 'other.sav')), (WHOLE, PART), lines)

    def test_no_waiting_time_runs_out_during_stop(self):
        # a file begun anew and never closed, and a removed one: their times would be over while Stop still waits for the game
        for name, steps, environment in (('unclosed', [('open', 'save.sav'), ('write', 'longer')], {'RECOMP_TEST_REST_OVER_OLD': '2800'}),
                                         ('gone', [('remove', 'save.sav')], {'RECOMP_TEST_QUIET': '2800'})):
            with self.subTest(name=name):
                saves = self.start_with()
                image = self.steps_game('stopped ' + name, [*steps, ('say', 'begun'), ('for ever',)])
                status, lines = self.play('--after=begun:2.2', image=image, **environment)
                self.assertTrue(any('begun' in line for line in lines), lines)
                self.assertEqual(self.saved(saves), WHOLE, lines)
                self.assertRegex(''.join(self.notices(lines)), 'The save from before that was kept')

    def notices(self, lines):
        return [line for line in lines if line.startswith('[notice]')]

    def test_a_long_save_over_an_older_one(self):
        # written without a rest for longer than the time after which an unclosed file counts: it goes in when it is closed, not before
        saves = self.start_with()
        image = self.steps_game('long save', [('open', 'save.sav'), ('write', 'longer'), *[('sleep', 0.1), ('write', 'part')] * 25, ('close',), ('say', 'all of it'), ('for ever',)])

        def until(lines, seen, look):
            end = time.monotonic() + 60
            while time.monotonic() < end and not any('all of it' in line for line in lines):
                look()
                time.sleep(0.002)
            look()
        seen, lines = self.watched(saves, image, until, RECOMP_TEST_REST_OVER_OLD='1500')
        self.assertEqual(seen, [WHOLE, LONGER + PART * 25], lines)

    def test_many_saves_that_cannot_take_their_places(self):
        names = [f's{n}.sav' for n in range(14)]
        held = os.path.join(self.here, 'held too')
        with open(held, 'w', encoding='ascii'):
            pass
        image = self.steps_game('many', [*[step for name in names for step in (('open', name), ('write', 'longer'), ('close',))], ('say', 'closed'), ('for ever',)])

        def play():
            self.start_with([*[step for name in names for step in (('open', name), ('write', 'whole'), ('close',))], ('exit',)])
            status, lines = self.play('--after=closed:0.3', image=image, RECOMP_TEST_HELD=held)
            self.assertTrue(any('closed' in line for line in lines), lines)
            return lines
        lines = self.quickest(3.5 if game.WINDOWS else 3.0, play)
        self.assertEqual(self.notices(lines)[-1].count('used at the next start'), len(names), lines)
        os.remove(held)
        self.next_start()
        saves = os.path.join(self.here, 'saves', 'wiiu', 'save')
        self.assertEqual([self.saved(saves, name) for name in names], [LONGER] * len(names))

    def test_a_slow_save_in_place_is_not_called_the_old_one(self):
        # (what lies there is accepted: it can't be told from a file at rest. But the player must not be told that it is the save from before)
        saves = self.start_with()
        image = self.steps_game('slow in place', [('edit', 'save.sav'), ('write', 'part'), ('sleep', 2.5), ('write', 'part'), ('say', 'more'), *[('sleep', 0.3), ('write', 'part')] * 30, ('for ever',)])
        status, lines = self.play('--after=more:1', image=image)
        told = ''.join(self.notices(lines))
        self.assertNotIn('from before that was kept', told, lines)
        self.assertRegex(told, 'as it was a moment before', lines)
        self.assertTrue(self.saved(saves).startswith(PART), lines)

    def test_a_pause_is_no_rest(self):
        saves = self.start_with()
        image = self.steps_game('paused in a save', [('sleep', 1), ('edit', 'save.sav'), ('write', 'part'), ('sleep', 0.8), ('write', 'part'), ('sleep', 0.8), ('write', 'part'), ('close',), ('say', 'closed'), ('for ever',)])
        seen = []
        with subprocess.Popen([self.hub, self.library, image, os.path.join(self.here, 'saves'), '--pause=1.4'], stdout=subprocess.PIPE, text=True) as hub:
            end = time.monotonic() + 30
            while time.monotonic() < end and (not seen or seen[-1] == WHOLE):
                content = self.saved(saves)
                if not seen or seen[-1] != content:
                    seen.append(content)
                time.sleep(0.002)
            hub.kill()
        self.assertEqual(seen, [WHOLE, PART * 3 + WHOLE[12:]])

    def test_two_handles_on_a_full_disk(self):
        for steps in ((('close',), ('look away',)), (('look away',), ('close',)), ()):
            with self.subTest(steps=steps):
                saves = self.start_with()
                image = self.steps_game(f'two handles {len(steps)} {steps[:1]}'.replace("'", ''), [('open', 'save.sav'), ('look', 'save.sav'), ('write', 'whole'), ('write', 'longer'), ('say', 'written'), *steps, ('exit',)])
                status, lines = self.play(image=image, RECOMP_TEST_DISK_FULL=str(len(WHOLE) + 3))
                self.assertTrue(any(line.startswith('[notice] The game could not save') for line in lines), lines)
                self.assertEqual(self.saved(saves), WHOLE, lines)

    def test_a_save_that_cannot_take_its_place(self):
        # The player hears of it while playing; it is tried again; and if it never can, it is kept and the next start puts it there
        saves = self.start_with()
        held = os.path.join(self.here, 'held.mark')     # ("held" is the folder of another test's program)
        image = self.steps_game('waits', [('open', 'save.sav'), ('write', 'longer'), ('close',), ('say', 'closed'), ('for ever',)])

        def until(lines, seen, look):
            end = time.monotonic() + 40
            while time.monotonic() < end and not any(line.startswith('[notice]') for line in lines):
                look()
                time.sleep(0.01)
            os.remove(held)
            time.sleep(3)
            look()
        with open(held, 'w', encoding='ascii'):
            pass
        seen, lines = self.watched(saves, image, until, RECOMP_TEST_HELD=held)
        self.assertEqual(seen, [WHOLE, LONGER], lines)
        self.assertEqual([line.split(':')[0] for line in lines if line.startswith('[notice]')], ['[notice] A save could not be put in its place yet'], lines)
        held += ' too'                                  # (Windows may still be at removing the first one)
        with open(held, 'w', encoding='ascii'):
            pass
        # (waiting for the game and for the save, together)

        def play():
            self.start_with()
            return self.play('--after=closed:0.3', image=image, RECOMP_TEST_HELD=held)[1]
        lines = self.quickest(3.0 if game.WINDOWS else 2.5, play)
        told = [line for line in lines if line.startswith('[notice]')]
        self.assertRegex(told[-1], 'A new save could not take the old one.*save.sav: .*kept beside it and used at the next start')
        self.assertEqual(self.saved(saves), WHOLE)
        os.remove(held)
        self.next_start()
        self.assertEqual((self.saved(saves), os.listdir(saves)), (LONGER, ['save.sav']))

    def test_start_waits_until_stop_is_through(self):
        for slow in ('', '700'):
            done = subprocess.run([self.hub, self.library, self.image, os.path.join(self.here, 'saves'), '--ends-like-main', '--seconds=1'], capture_output=True, text=True, timeout=120,
                                  env={**os.environ, 'RECOMP_TEST_SLOW_STOP': slow or '0'})
            self.assertEqual(done.returncode, 0, done.stdout)

    def test_no_room_for_a_copy_of_a_save_that_is_changed(self):
        saves = self.start_with()
        image = self.steps_game('no room', [('edit', 'save.sav'), ('write', 'part'), ('say', 'written'), ('close',), ('exit',)])
        status, lines = self.play(image=image, RECOMP_TEST_DISK_FULL=str(len(WHOLE) - 1))
        self.assertEqual([line.split(':')[0] for line in lines if line.startswith('[notice]')], ['[notice] The game could not save'], lines)
        self.assertTrue(any(re.search(r'written -\d+$', line) for line in lines), lines)
        self.assertEqual(self.saved(saves), WHOLE)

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

    def test_a_game_that_takes_long_to_give_everything_back_ends_by_itself(self):
        # it saves nothing in that time, but it gave up the screen: it is leaving
        with open(os.path.join(self.here, 'tidy.rpx'), 'wb') as out:
            out.write(game_file(tidy=True))
        build_cafe_game.main([os.path.join(self.here, 'tidy.rpx'), '--out', os.path.join(self.here, 'tidy')])
        status, lines = self.play('--seconds=1', image=os.path.join(self.here, 'tidy', 'cafe_image.bin'))
        self.assertEqual(status, 0, lines)
        self.assertIn('[info] the game ended itself (5)', lines)

    def test_a_full_disk_is_told_and_the_old_save_stays(self):
        image, saves = self.saving_game('full disk', ends=True)
        self.play(image=image)
        # Nothing longer than that fits any more
        for most in (len(NEW), 0):
            status, lines = self.play(image=image, RECOMP_TEST_DISK_FULL=str(most))
            self.assertEqual(status, 1, lines)
            self.assertEqual([line.split(':')[0] for line in lines if line.startswith('[notice]')], ['[notice] The game could not save'])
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
        end = time.monotonic() + 2
        while True:
            try:
                with open(os.path.join(saves, *name.split('/')), 'rb') as f:
                    return f.read()
            except PermissionError:                              # (Windows, at the moment a new file takes its place)
                if time.monotonic() > end:
                    raise
                time.sleep(0.005)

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

    def test_a_game_that_fails_in_the_middle_of_a_save_counts_as_cut_off(self):
        saves = self.start_with()
        image = self.steps_game('fails', [('open', 'save.sav'), ('write', 'longer'), ('open', 'new.sav'), ('write', 'part'), ('say', 'half saved'), ('fail',)])
        status, lines = self.play(image=image)
        self.assertTrue(any('half saved' in line for line in lines), lines)
        self.assertTrue(any('no way to go on' in line for line in lines), lines)
        self.assertEqual(self.saved(saves), WHOLE, lines)
        self.assertEqual(os.listdir(saves), ['save.sav'])

    def test_a_rename_into_a_folder_that_is_not_there(self):
        saves = self.start_with()
        image = self.steps_game('wanderer', [('rename', 'save.sav', 'nowhere/save.sav'), ('say', 'renamed'), ('exit',)])
        status, lines = self.play(image=image)
        self.assertTrue(any(re.search(r'renamed -\d+$', line) for line in lines), lines)
        self.assertEqual(self.saved(saves), WHOLE)
        self.assertEqual(os.listdir(saves), ['save.sav'])

    def test_a_folder_does_not_take_a_files_place(self):
        saves = self.start_with([('open', 'save.sav'), ('write', 'whole'), ('close',), ('mkdir', 'd'), ('open', 'd/a'), ('write', 'part'), ('close',), ('exit',)])
        image = self.steps_game('mixes up', [('rename', 'd', 'save.sav'), ('say', 'folder'), ('rename', 'save.sav', 'd'), ('say', 'file'), ('exit',)])
        status, lines = self.play(image=image)
        for words in ('folder', 'file'):
            self.assertTrue(any(re.search(rf'\] {words} -\d+$', line) for line in lines), (words, lines))
        self.assertEqual((self.saved(saves), self.saved(saves, 'd/a')), (WHOLE, PART))
        # but it does when the game has removed that one before
        status, lines = self.play(image=self.steps_game('tidies up', [('remove', 'save.sav'), ('rename', 'd', 'save.sav'), ('say', 'folder'), ('exit',)]))
        self.assertTrue(any(line.endswith('folder 0') for line in lines), lines)
        self.assertEqual(self.saved(saves, 'save.sav/a'), PART)
        self.assertEqual(os.listdir(saves), ['save.sav'])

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
        self.assertEqual([name.lower() for name in os.listdir(saves)], ['save.sav'])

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

    @unittest.skipUnless(game.WINDOWS, 'only Windows refuses to replace a file another program has open')
    def test_a_save_that_another_program_holds(self):
        saves = self.start_with()
        image = self.steps_game('held', [('open', 'save.sav'), ('write', 'longer'), ('close',), ('say', 'closed'), ('sleep', 3), ('exit',)])
        for lets_go in (True, False):
            with self.subTest(lets_go=lets_go):
                self.start_with()
                notices = []
                with open(os.path.join(saves, 'save.sav'), 'rb') as held:        # (as a backup program or a virus scanner may)
                    with subprocess.Popen([self.hub, self.library, image, os.path.join(self.here, 'saves')], stdout=subprocess.PIPE, text=True) as hub:
                        for line in hub.stdout:
                            if 'closed' in line and lets_go:
                                held.close()
                            if line.startswith('[notice]'):
                                notices.append(line)
                self.assertEqual(self.saved(saves), LONGER if lets_go else WHOLE)
                self.assertEqual(len(os.listdir(saves)), 1 if lets_go else 2)
                if lets_go:
                    self.assertEqual(notices, [])
                else:
                    self.assertRegex(''.join(notices), 'could not take the old one.*used at the next start')
                    # still held at the next start: said, and the new one is kept on; let go: it takes its place
                    with open(os.path.join(saves, 'save.sav'), 'rb'):
                        status, lines = self.play(image=self.steps_game('nothing', [('exit',)]))
                        self.assertTrue(any('still has the save open' in line for line in lines), lines)
                        self.assertEqual(self.saved(saves), WHOLE)
                    self.next_start()
                    self.assertEqual(self.saved(saves), LONGER)
                    self.assertEqual(os.listdir(saves), ['save.sav'])

    def test_a_save_removed_on_purpose_stays_removed_when_the_program_is_killed_later(self):
        # The game removes its save and asks for nothing more. After the quiet time the removed file goes for good
        # even without another file request (the works' thread settles when it has nothing to do), so it isn't there
        # again when the program is killed afterwards.
        saves = self.start_with()
        image = self.steps_game('deleter', [('remove', 'save.sav'), ('say', 'removed'), ('for ever',)])
        with subprocess.Popen([self.hub, self.library, image, os.path.join(self.here, 'saves'), '--seconds=30'], stdout=subprocess.PIPE,
                              text=True, env={**os.environ, 'RECOMP_TEST_QUIET': '300'}) as hub:
            for line in hub.stdout:
                if 'removed' in line:
                    self.assertIn('removed 0', line)
                    break
            time.sleep(2.5)                                      # (quiet time 0.3 s, the idle step 1 s)
            hub.kill()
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
                # once while it plays, briefly, and at the end with the library's name
                self.assertEqual(self.told(lines), ["[notice] Something in this game may not work: It uses a part of the Wii U that RecompArch doesn't have yet. It goes on without it.",
                                                    "[notice] This game uses parts of the Wii U that RecompArch doesn't have yet: It called 1 function of the console "
                                                    'that is not there yet (coreinit). Something may have looked, sounded or behaved wrong; the log names them.'])
                self.assertTrue(any('went on' in line for line in lines), lines)
                self.assertLess(lines.index(self.told(lines)[0]), [n for n, line in enumerate(lines) if 'went on' in line][0])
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

    def told(self, lines):
        return [line for line in lines if line.startswith('[notice]')]

    def answers(self, name, calls, options=(), environment={}, **data):
        """Plays a game that makes these calls: (what it said, the notices to the player, all lines)."""
        status, lines = self.play(*options, image=self.built(name, calls_game_file(calls, **data)), **environment)
        self.assertIn('[info] the game ended itself (5)', lines)
        return [line.split('] ', 2)[-1] for line in lines if '[OSConsole]' in line], self.told(lines), lines

    def test_what_missing_functions_answer(self):
        # Mostly 0; a failure where the function would have handed out something; a C++ constructor gives its object back
        calls = {('nn_nfp', 'GetTagInfo__Q2_2nn3nfpFPQ3_2nn3nfp7TagInfo', 0): 'c0000001', ('nn_nfp', 'IsMadeUp__Q2_2nn3nfpFv'): '0',
                 ('nn_nfp', 'GetMadeUp__Q3_2nn3nfp4TagsCFPCcPA11_wUi', 0, 0, 0): 'c0000001', ('nn_nfp', 'GetMadeUp__Q3_2nn3nfp5PagesCFPCcRCQ3_2nn3nfp5TagIdUi', 0, 0, 0): '0',
                 ('nn_nfp', 'SetMadeUp__Q3_2nn3nfp4TagsFPUcUi', 0, 0): '0', ('nn_nfp', 'MountRom__Q2_2nn3nfpFv'): 'c0000001',
                 ('mic', 'MICOpen', 0): 'fffffff9', ('nsyshid', 'HIDRead', 0): 'ffffffff', ('coreinit', 'NoConsoleHasThis'): '0', ('coreinit', 'OSGetSecurityLevel'): '0',
                 ('nn_olv', '__ct__Q3_2nn3olv9MadeUpOneFv', 0x1234): '1234', ('nn_olv', 'GetBodyText__Q3_2nn3olv18DownloadedDataBaseCFPwUi', 0, 0, 0): 'c0000001',
                 ('nlibcurl', 'curl_easy_perform', 0): '7', ('gx2', 'GX2PerfGetMadeUp'): '0'}
        for compiled in '10':
            with self.subTest(compiled=compiled):
                said, told, lines = self.answers('misses', [*calls, ('coreinit', 'NoConsoleHasThis')], (f'--set=compiled={compiled}',))
                self.assertEqual([line.split()[-1] for line in said], [*calls.values(), '0'], lines)
                self.assertEqual(len(told), 2, lines)
                self.assertRegex(told[1], r'It called 10 functions of the console that are not there yet \((nn_nfp|mic|nsyshid|coreinit)(, (nn_nfp|mic|nsyshid|coreinit)){3}\)')
                for _, name, *_ in calls:                        # (the log names each, once)
                    self.assertEqual(sum(f'.{name}, which is not there yet' in line for line in lines), 1, name)
        # nothing but the network's: a console without one does the same
        said, told, lines = self.answers('online', [('nn_fp', 'LoginAsync__Q2_2nn2fpFPFQ2_2nn6ResultPv_vPv', 0, 0), ('nsysnet', 'mw_socket')])
        self.assertEqual(([line.split()[-1] for line in said], told), (['c0000001', 'ffffffff'], []), lines)

    def test_missing_functions_a_game_cannot_do_without(self):
        # one that hands out data we know nothing about, and one that goes on somewhere else
        for library, name in (('padscore', 'KPADGetMadeUpThing'), ('coreinit', 'OSSwitchStack')):
            with self.subTest(name=name):
                status, lines = self.play(image=self.built('stops at ' + name, calls_game_file([(library, name, 0)])))
                self.assertEqual(status, 1, lines)
                self.assertEqual(len(self.told(lines)), 1, lines)
                self.assertIn(f"This game uses {name} of the console's {library} library, which RecompArch doesn't have yet.", self.told(lines)[0])

    def test_the_consoles_own_font(self):
        calls = [('coreinit', 'OSGetSharedData', which, 0, 'one', 'two') for which in (0, 3, 4)]
        calls = [step for call in calls for step in (call, ('hex', 'one'), ('hex', 'two'))]
        font = os.path.join(self.here, 'font.ttf')
        with open(font, 'wb') as out:
            out.write(b'made up' * 6)
        image = self.built('font', calls_game_file(calls, one=b'\xFF' * 16, two=b'\xFF' * 16))
        for file, answers in ((font, ['1', 'f8000000', '2a'] * 2 + ['0'] * 3), (os.path.join(self.here, 'no font.ttf'), ['0'] * 9)):
            status, lines = self.play(image=image, RECOMP_WIIU_FONT=file)
            self.assertEqual([line.split()[-1] for line in lines if '[OSConsole]' in line], answers, lines)

    def test_files_of_the_consoles_own_storage(self):
        # the names of languages and countries (data/wiiu), as games read them; nothing can be written there
        storage = os.path.join(HERE, '..', '..', 'data', 'wiiu', 'mlc')
        here, at = ('client a', 'block a'), '/vol/storage_mlc01/sys/title/0005001b/1005c000/content/'
        calls = [('coreinit', 'FSOpenFile', *here, 'names', 'mode', 'file a', 0xFFFFFFFF), ('coreinit', 'FSReadFile', *here, 'text', 1, 11, '*', 0, 0), ('coreinit', 'FSCloseFile', *here, '*', 0),
                 ('say', 'text'), ('coreinit', 'FSOpenFile', *here, 'names', 'write', 'file a', 0xFFFFFFFF)]
        status, lines = self.play(image=self.built('storage', calls_game_file(calls, names=at + 'language.txt', mode='r', write='w', text=b'\0' * 64)), RECOMP_WIIU_MLC=storage)
        said = [line.split('] ', 2)[-1] for line in lines if '[OSConsole]' in line]
        self.assertEqual(said[:3], ['FSOpenFile 0', 'FSReadFile b', 'FSCloseFile 0'], lines)
        self.assertIn('"ja",', said, lines)
        self.assertNotEqual(said[-1], 'FSOpenFile 0', lines)

    def test_the_players_part_of_that_storage(self):
        # What titles share is kept, for every game: the list of Miis, which games make when there is none. A file of the
        # player's own console comes before ours
        here, mlc = ('client a', 'block a'), os.path.join(self.here, 'saves', 'wiiu', 'mlc')
        miis, parts = 'usr/save/00050010/1004a100/user/common/db/FFL_HDB.dat', 'sys/title/0005001b/10056000/content/FFLResMiddle.dat'
        write = [('coreinit', 'FSOpenFile', *here, 'names', 'write', 'file a', 0xFFFFFFFF), ('coreinit', 'FSWriteFile', *here, 'text', 1, 4, '*', 0, 0xFFFFFFFF), ('coreinit', 'FSCloseFile', *here, '*', 0)]
        read = [('coreinit', 'FSOpenFile', *here, 'names', 'mode', 'file a', 0xFFFFFFFF), ('coreinit', 'FSReadFile', *here, 'text', 1, 4, '*', 0, 0), ('say', 'text')]

        def play(name, calls, file, text):
            status, lines = self.play(image=self.built(name, calls_game_file(calls, names='/vol/storage_mlc01/' + file, mode='r', write='w', text=text.ljust(64, b'\0'))),
                                      RECOMP_WIIU_MLC=os.path.join(HERE, '..', '..', 'data', 'wiiu', 'mlc'))
            return [line.split('] ', 2)[-1] for line in lines if '[OSConsole]' in line]
        self.assertEqual(play('miis made', write, miis, b'made'), ['FSOpenFile 0', 'FSWriteFile 4', 'FSCloseFile 0'])
        with open(os.path.join(mlc, *miis.split('/')), 'rb') as f:
            self.assertEqual(f.read(), b'made')
        self.assertEqual(play('miis read', read, miis, b'')[-1], 'made')
        self.assertEqual(play('parts', read, parts, b'')[-1], 'FFRA')
        os.makedirs(os.path.dirname(os.path.join(mlc, parts)))
        with open(os.path.join(mlc, parts), 'wb') as f:
            f.write(b'mine')
        self.assertEqual(play('own parts', read, parts, b'')[-1], 'mine')
        self.assertNotEqual(play('own parts kept', write, parts, b'gone')[0], 'FSOpenFile 0')

    def test_the_stand_ins_for_mii_parts(self):
        # what lies in data/ is what the tool makes, and every part it names is inside the file
        content = os.path.join(HERE, '..', '..', 'data', 'wiiu', 'mlc', 'sys', 'title', '0005001b', '10056000', 'content')
        made = os.path.join(self.here, 'mii parts')
        subprocess.run([sys.executable, os.path.join(HERE, '..', 'wiiu', 'blank_mii_parts.py'), '--out', made], check=True, capture_output=True)
        self.assertEqual(sorted(os.listdir(made)), sorted(os.listdir(content)))
        for name in os.listdir(made):
            with open(os.path.join(made, name), 'rb') as a, open(os.path.join(content, name), 'rb') as b:
                data = a.read()
                self.assertEqual(data, b.read(), name)
            for table, count in ((0x40, 317), (0x1440, 857)):
                for i in range(count):
                    at, size, stored = struct.unpack_from('>III', data, table + 16 * i)
                    self.assertTrue(at and size == stored and at + size <= len(data), (name, table, i))

    def test_no_friends(self):
        said, told, lines = self.answers('friends', [('nn_fp', 'GetFriendList__Q2_2nn2fpFPUiT1UiT3', 'one', 'two', 0, 100), ('hex', 'two'), ('nn_fp', 'HasLoggedIn__Q2_2nn2fpFv')],
                                         one=b'\xFF' * 16, two=b'\xFF' * 16)
        self.assertEqual(([line.split()[-1] for line in said], told), (['0', '0', '0'], []), lines)

    def test_settings_that_are_asked_for(self):
        said, told, lines = self.answers('settings asked for', [
            ('vpad', 'VPADGetAccParam', 0, 'one', 'two'), ('hex', 'one'), ('hex', 'two'), ('vpad', 'VPADGetTPCalibrationParam', 0, 'one'), ('hex', 'one'),
            ('sndcore2', 'AXGetDRCVSMode', 'two'), ('hex', 'two')], one=b'\xFF' * 16, two=b'\xFF' * 16)
        self.assertEqual(told, [], lines)
        self.assertEqual([line for line in said if line.startswith(('one', 'two'))], ['one 0', 'two 0', 'one 5c00fe', 'two 0'], lines)

    def test_functions_that_change_nothing_here(self):
        said, told, lines = self.answers('settings', [
            ('coreinit', 'IMDisableDim'), ('coreinit', 'IMIsDimEnabled', 'out'), ('hex', 'out'), ('coreinit', 'IMEnableDim'), ('coreinit', 'IMIsDimEnabled', 'out'), ('hex', 'out'),
            ('coreinit', 'IMGetTimeBeforeAPD', 'out'), ('hex', 'out'), ('padscore', 'KPADReset'), ('padscore', 'WPADGetStatus'), ('vpad', 'VPADSetSensorBar', 0, 0),
            ('sysapp', '_SYSGetSystemApplicationTitleId', 0), ('sysapp', '_SYSGetSystemApplicationTitleId', 99), ('nn_ac', 'Connect__Q2_2nn2acFv'), ('nn_ac', 'GetLastErrorCode__Q2_2nn2acFPUi', 'out'), ('hex', 'out')],
            out=b'\xFF' * 4)
        self.assertEqual(told, [], lines)
        self.assertEqual([line for line in said if line.startswith('out')], ['out 0', 'out 1', 'out 708', 'out 0'], lines)
        self.assertEqual([line.split()[-1] for line in said if 'TitleId' in line], ['50010', '0'], lines)
        by_name = dict(line.split() for line in said)
        self.assertEqual(by_name['KPADReset'], '0')
        self.assertEqual(by_name['WPADGetStatus'], '1')              # (the library is ready, though there is no controller)
        self.assertGreaterEqual(int(by_name['Connect__Q2_2nn2acFv'], 16), 1 << 31)      # (a failure: there is no network)

    def test_going_online_in_the_background_begins_and_then_fails(self):
        # A game whose call is refused may stop asking, and wait for good at its end (Bayonetta 2)
        state, error, out = 'GetStatus__Q2_2nn2acFPQ3_2nn2ac6Status', 'GetLastErrorCode__Q2_2nn2acFPUi', ('hex', 'out')
        said, told, lines = self.answers('goes online', [
            ('nn_ac', 'Initialize__Q2_2nn2acFv'), ('nn_ac', error, 'out'), out, ('nn_ac', 'ConnectAsync__Q2_2nn2acFv'), ('nn_ac', state, 'out'), out,
            ('nn_ac', 'GetConnectStatus__Q2_2nn2acFPQ3_2nn2ac6Status', 'out'), out, ('nn_ac', error, 'out'), out,
            ('nn_ac', 'Close__Q2_2nn2acFv'), ('nn_ac', 'GetCloseStatus__Q2_2nn2acFPQ3_2nn2ac6Status', 'out'), out, ('nn_ac', error, 'out'), out], out=b'\x55' * 4)
        self.assertEqual(told, [], lines)
        self.assertEqual([line for line in said if line.startswith('out')], ['out 0', 'out ffffffff', 'out ffffffff', f'out {1030001:x}', 'out 0', 'out 0'], lines)
        self.assertEqual({line.split()[-1] for line in said if not line.startswith('out')}, {'0'}, lines)      # (every call itself went well)

    def test_the_result_of_going_online_is_no_success(self):
        # by the C names as by the C++ ones: the call begins, and what it hands out afterwards is a failure (below zero), never 0
        result = 'GetConnectResult__Q2_2nn2acFPQ2_2nn6Result'
        for begin, close in (('ConnectAsync__Q2_2nn2acFv', 'Close__Q2_2nn2acFv'), ('ACConnectAsync', 'ACClose')):
            with self.subTest(begin=begin):
                said, told, lines = self.answers('result ' + begin, [
                    ('nn_ac', 'ACInitialize'), ('nn_ac', begin), ('nn_ac', 'GetStatus__Q2_2nn2acFPQ3_2nn2ac6Status', 'out'), ('hex', 'out'),
                    ('nn_ac', result, 'out'), ('hex', 'out'), ('nn_ac', close),
                    ('nn_ac', 'GetStatus__Q2_2nn2acFPQ3_2nn2ac6Status', 'out'), ('hex', 'out')], out=b'\x55' * 4)
                self.assertEqual(told, [], lines)
                failure = f'{5 << 29 | 13 << 20 | 1:x}'
                self.assertEqual([line for line in said if line.startswith('out')], ['out ffffffff', 'out ' + failure, 'out 0'], lines)
                answered = [line.split() for line in said if not line.startswith('out')]
                self.assertEqual([answer for name, answer in answered if name != result], ['0'] * 5, lines)
                self.assertEqual([answer for name, answer in answered if name == result], [failure], lines)

    def test_the_film_decoder_is_there_before_the_game(self):
        # loaded in the middle of a game, it could stop the console for long on a full PC. A game without films doesn't load it
        said, told, lines = self.answers('has films', [('h264', 'H264DECCheckMemSegmentation', 0, 0x100)])
        films = [i for i, line in enumerate(lines) if '] films: ' in line]
        self.assertEqual(len(films), 1, lines)
        self.assertLess(films[0], next(i for i, line in enumerate(lines) if '[OSConsole]' in line), lines)
        said, told, lines = self.answers('has no films', [('vpad', 'VPADSetSensorBar', 0, 0)])
        self.assertFalse([line for line in lines if '] films: ' in line], lines)

    def test_the_state_of_going_online_by_the_c_names(self):
        # homebrew asks by these: once it has begun, the state is "failed", with an error; closed again, neither is left. None ends the game
        asks = [(('nn_ac', name, 'out'), ('hex', 'out')) for name in ('ACGetStatus', 'ACGetConnectStatus', 'ACGetLastErrorCode')]
        asks = [call for ask in asks for call in ask]
        said, told, lines = self.answers('asks by the C names', [('nn_ac', 'ACInitialize'), *asks, ('nn_ac', 'ACConnectAsync'), *asks, ('nn_ac', 'ACClose'), *asks], out=b'\x55' * 4)
        self.assertEqual(told, [], lines)
        self.assertEqual([line for line in said if line.startswith('out')], ['out 0'] * 3 + ['out ffffffff', 'out ffffffff', f'out {1030001:x}'] + ['out 0'] * 3, lines)
        self.assertEqual({line.split()[-1] for line in said if not line.startswith('out')}, {'0'}, lines)      # (every call itself went well)

    def test_a_refused_connection_by_the_c_names(self):
        # the call itself is refused, and the state and the error say the same afterwards, never "connected"
        asks = [('nn_ac', 'ACGetStatus', 'out'), ('hex', 'out'), ('nn_ac', 'ACGetConnectStatus', 'out'), ('hex', 'out'), ('nn_ac', 'ACGetLastErrorCode', 'out'), ('hex', 'out')]
        for connect in (('nn_ac', 'ACConnect'), ('nn_ac', 'ACConnectWithConfigId', 1)):
            with self.subTest(connect=connect[1]):
                said, told, lines = self.answers('refused ' + connect[1], [('nn_ac', 'ACInitialize'), connect, *asks, ('nn_ac', 'ACClose'), *asks], out=b'\x55' * 4)
                self.assertEqual(told, [], lines)
                self.assertIn(f'{connect[1]} {5 << 29 | 13 << 20 | 1:x}', said, lines)
                self.assertEqual([line for line in said if line.startswith('out')], ['out ffffffff', 'out ffffffff', f'out {1030001:x}'] + ['out 0'] * 3, lines)

    def test_the_player_and_the_players_saves(self):
        shutil.rmtree(os.path.join(self.here, 'saves'), ignore_errors=True)
        here = ('client a', 'block a')

        def write(slot, path, content, size):
            return [('nn_save', 'SAVEOpenFile', *here, slot, path, 'mode', 'file a', 0), ('coreinit', 'FSWriteFile', *here, content, 1, size, '*', 0, 0),
                    ('coreinit', 'FSCloseFile', *here, '*', 0)]
        calls = [('nn_save', 'SAVEInit'), ('nn_save', 'SAVEInitSaveDir', 1), ('nn_save', 'SAVEInitSaveDir', 255), ('nn_save', 'SAVEInitSaveDir', 5),
                 ('nn_act', 'GetMii__Q2_2nn3actFP12FFLStoreData', 'mii'), *write(1, 'one', 'mii', 96), *write(255, 'one', 'mii', 4), *write(255, 'two', 'mii', 8),
                 ('nn_save', 'SAVERename', *here, 1, 'one', 'two', 0), ('nn_save', 'SAVERemove', *here, 255, 'one', 0),
                 ('nn_save', 'SAVEOpenFile', *here, 5, 'one', 'mode', 'file a', 0),
                 ('nn_save', 'SAVEOpenFile', *here, 1, 'long', 'mode', 'file a', 0),
                 ('nn_act', 'GetSlotNo__Q2_2nn3actFv'), ('nn_act', 'GetPersistentId__Q2_2nn3actFv'), ('nn_act', 'IsSlotOccupied__Q2_2nn3actFUc', 2),
                 ('nn_act', 'IsNetworkAccount__Q2_2nn3actFv'), ('nn_act', 'AcquireNexServiceToken__Q2_2nn3actFP26ACTNexAuthenticationResultUi', 'out', 0),
                 ('nn_act', 'GetMiiName__Q2_2nn3actFPw', 'out'), ('hex', 'out'), ('nn_aoc', 'AOC_ListTitle', 'out'), ('hex', 'out'),
                 ('nn_save', 'SAVEGetSharedDataTitlePath', 0x0005001B, 0x10056000, 'one', 'out', 64), ('say', 'out'),
                 ('nn_save', 'SAVEGetSharedDataTitlePath', 0x0005001B, 0x10056000, 'one', 'out', 20)]
        said, told, lines = self.answers('player', calls, one='one.sav', two='two.sav', long='x' * 700, mode='w', mii=b'\0' * 96, out=b'\xFF' * 64)
        self.assertEqual(told, [], lines)

        def each(name):
            return [line.split()[-1] for line in said if line.startswith(name)]
        self.assertEqual(each('SAVEInitSaveDir'), ['0', '0', 'fffffffa'])                                # (not found)
        self.assertEqual(each('SAVEOpenFile'), ['0', '0', '0', 'fffffffa', 'fffffc00'], lines)
        self.assertEqual(each('FSWriteFile'), ['60', '4', '8'])
        self.assertEqual(each('SAVERe'), ['0', '0'])
        self.assertEqual([each(name)[0] for name in ('GetSlotNo', 'GetPersistentId', 'IsSlotOccupied', 'IsNetworkAccount', 'AcquireNex')],
                         ['1', '80000001', '0', '0', 'a0700001'])
        self.assertEqual(each('out '), ['50006c', '0'])                                                  # ("Pl")
        self.assertIn('/vol/storage_mlc01/sys/title/0005001b/10056000/content/one.sav', said)
        self.assertEqual(each('SAVEGetShared')[0], '0')
        self.assertNotEqual(each('SAVEGetShared')[1], '0')                                               # (no room for it)
        saves = os.path.join(self.here, 'saves', 'wiiu', 'save')
        self.assertEqual(sorted(os.listdir(saves)), ['80000001', 'common'])
        self.assertEqual([os.listdir(os.path.join(saves, player)) for player in ('80000001', 'common')], [['two.sav'], ['two.sav']])
        # The Mii: its checksum is right when the whole of it, as one polynomial over two, leaves nothing by x^16 + x^12 + x^5 + 1
        mii = self.saved(saves, '80000001/two.sav')
        rest = int.from_bytes(mii, 'big')
        for bit in range(8 * len(mii) - 1, 15, -1):
            if rest >> bit & 1:
                rest ^= 0x11021 << (bit - 16)
        self.assertEqual((len(mii), rest), (96, 0))
        self.assertTrue(any(mii))
        self.assertTrue(mii[0x0C] & 0x80)                          # (not a special one, which the Wii U doesn't take)
        self.assertEqual(mii[0x1A:0x2E].decode('utf-16-le').rstrip('\0'), 'Player')

    def test_the_consoles_message_and_keyboard(self):
        state, answered = 'ErrEulaGetStateErrorViewer__3RplFv', 'ErrEulaIsDecideSelectButtonError__3RplFv'
        appear, disappear = 'ErrEulaAppearError__3RplFRCQ3_2nn7erreula9AppearArg', 'ErrEulaDisappearError__3RplFv'
        wide = {name: text.encode('utf-16-be') + b'\0\0' for name, text in {'text': 'Saved \u00e4 \U0001F600. Go on?', 'title': 'My game'}.items()}
        said, told, lines = self.answers('asks', [
            ('put', 'message', 0x18, 'text'), ('put', 'message', 0x24, 'title'), ('erreula', state), ('erreula', answered), ('erreula', appear, 'message'), ('erreula', state),
            ('erreula', answered), ('erreula', disappear), ('erreula', state), ('erreula', appear, 'error'), ('erreula', disappear),
            ('swkbd', 'SwkbdIsDecideOkButton__3RplFPb', 0), ('swkbd', 'SwkbdAppearInputForm__3RplFRCQ3_2nn5swkbd9AppearArg', 0), ('swkbd', 'SwkbdIsDecideOkButton__3RplFPb', 0),
            ('swkbd', '*SwkbdGetInputFormString__3RplFv'), ('swkbd', 'SwkbdDisappearInputForm__3RplFv'), ('swkbd', 'SwkbdGetStateInputForm__3RplFv')],
            message=struct.pack('>10I', 1, *[0] * 9), error=struct.pack('>10I', 0, 0, 0, 0, 1603203, *[0] * 5), **wide)
        self.assertEqual(told, ['[notice] My game: Saved \u00e4 \U0001F600. Go on?', '[notice] The game says: Error 160-3203'], lines)
        for name, answers in ((state, ['0', '2', '0']), (answered, ['0', '1']), ('SwkbdIsDecideOkButton__3RplFPb', ['0', '1']),
                              ('SwkbdGetInputFormString__3RplFv', ['50006c']), ('SwkbdGetStateInputForm__3RplFv', ['0'])):
            self.assertEqual([line.split()[-1] for line in said if line.startswith(name)], answers, name)

    def test_a_film(self):
        # A film made on the spot: what a game asks before it, and its pictures: one whose points are stored as they are, and one that
        # repeats it. By the system's decoder; without one (RECOMP_NO_FILMS) a black picture for each piece and a notice.
        def shown(a):                                            # the game's function for a picture: says its size and first points
            a.enter('shown', 31)
            a.code(m.lwz(31, 4, 3), m.lwz(31, 0, 31), m.lwz(4, 0x10, 31), m.lwz(5, 0x14, 31), m.lwz(6, 0x18, 31), m.lwz(7, 0x44, 31), m.lwz(8, 256 * 48, 7), m.lwz(7, 0, 7))
            a.address(3, 'picture')
            a.call('OSReport')
            a.leave()

        def part(kind, *values):                                 # (value, bits); a number alone is written as the standard's ue(v)
            bits = ''.join(f'{v[0]:0{v[1]}b}' if isinstance(v, tuple) else '0' * ((v + 1).bit_length() - 1) + f'{v + 1:b}' for v in values) + '1'
            bits += '0' * (-len(bits) % 8)
            return b'\0\0\0\1' + bytes([kind]) + int(bits, 2).to_bytes(len(bits) // 8, 'big')      # (none of these looks like a mark inside)
        # 64 x 48, the lowest 8 rows cropped away; pictures shown as they come
        sizes = part(0x67, (66, 8), (0xC0, 8), (30, 8), 0, 0, 2, 1, (0, 1), 3, 2, (1, 1), (1, 1), (1, 1), 0, 0, 0, 4, (0, 1))
        rest = part(0x68, 0, 0, (0, 2), 0, 0, 0, (0, 3), 0, 0, 0, (4, 3))
        whole = [0, 7, 0, (0, 4), 0, (0, 2), 0, 1]
        for block in range(12):                                  # each begins at a whole byte: 25, zeros, 256 points and 2 x 64 of colour
            whole.append(25)
            used = sum(v[1] if isinstance(v, tuple) else 2 * (v + 1).bit_length() - 1 for v in whole)
            whole += [(0, -used % 8), (int.from_bytes(b'\x51' * 256 + b'\x62' * 64 + b'\x73' * 64, 'big'), 384 * 8)] if used % 8 else [(int.from_bytes(b'\x51' * 256 + b'\x62' * 64 + b'\x73' * 64, 'big'), 384 * 8)]
        first, second = sizes + rest + part(0x65, *whole), part(0x41, 0, 5, 0, (1, 4), (0, 3), 0, 1, 12)
        stream = b'\x99' * 4 + first + second
        for off in (True, False):
            with self.subTest(off=off):
                said, told, lines = self.answers('films', [
                    ('h264', 'H264DECMemoryRequirement', 66, 30, 64, 40, 'out'), ('hex', 'out'), ('h264', 'H264DECMemoryRequirement', 66, 30, 16, 40, 'out'),
                    ('h264', 'H264DECFindDecstartpoint', 'stream', len(stream), 'out'), ('hex', 'out'), ('h264', 'H264DECFindIdrpoint', 'stream', 4, 'out'),
                    ('h264', 'H264DECCheckDecunitLength', 'film', 'stream', len(stream), 4, 'out'), ('hex', 'out'),
                    ('h264', 'H264DECGetImageSize', 'stream', len(stream), 4, 'out', 'high'), ('hex', 'out'), ('hex', 'high'),
                    ('h264', 'H264DECInitParam', 0x1000, 'film'), ('h264', 'H264DECSetParam_FPTR_OUTPUT', 'film', 'shown'), ('h264', 'H264DECSetParam_OUTPUT_PER_FRAME', 'film', 1),
                    ('h264', 'H264DECOpen', 'film'), ('h264', 'H264DECBegin', 'film'), ('h264', 'H264DECSetBitstream', 'film', 'first', len(first)), ('h264', 'H264DECExecute', 'film', 'image'),
                    ('h264', 'H264DECSetBitstream', 'film', 'second', len(second)),
                    ('h264', 'H264DECExecute', 'film', 'image'), ('h264', 'H264DECEnd', 'film'), ('h264', 'H264DECClose', 'film'), ('h264', 'H264DECExecute', 'film', 'image')],
                    environment={'RECOMP_NO_FILMS': '1'} if off else {}, before=shown, picture='picture %d x %d, %d, %x %x\n', stream=stream, first=first, second=second,
                    film=b'\0' * 0x100, out=b'\xFF' * 4, high=b'\xFF' * 4, image=b'\xFF' * (256 * 72))
                self.assertLessEqual(len(told), 1, lines)
                self.assertTrue(told or not off, lines)
                for notice in told:                              # (off, or this system has no decoder)
                    self.assertRegex(notice, r'\[notice\] The game plays a film: .*the game goes on after it\.' if not off else r'switched off \(RECOMP_NO_FILMS\)')
                self.assertEqual([line for line in said if line.startswith('picture')], ['picture 64 x 48, 256, ' + ('10101010 80808080' if told else '51515151 62736273')] * 2, lines)
                self.assertEqual([line.split()[-1] for line in said if line.startswith(('out', 'high'))], [f'{0x1FA4 * 1024 + 0x447:x}', '4', f'{len(first):x}', '40', '30'], lines)
                self.assertEqual([line.split()[-1] for line in said if line.startswith('H264DECMemory')], ['0', '1010000'])
                self.assertEqual([line.split()[-1] for line in said if line.startswith('H264DECExecute')], ['e4', 'e4', '1010000'])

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
