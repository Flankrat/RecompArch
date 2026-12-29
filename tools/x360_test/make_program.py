# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes RecompArch's own Xbox 360 test program: a folder with a default.xex that isn't encrypted, so the hub
installs, builds and plays it without a console key (recipes/x360/owntest).

  python tools/x360_test/make_program.py <folder>            for the hub: choose <folder>/default.xex
  python tools/x360_test/make_program.py <folder> --auto     saves by itself after a second and then ends
  python tools/x360_test/make_program.py <folder> --iso      a disc image, <folder>/x360-test.iso, for a game folder

What it does on the screen and in the log (its lines begin with "owntest:"):
  picture   its name, a counter, a square that moves and a background that changes, 60 times a second
  sound     a tone, 375 Hz and 750 Hz in turn, half a second each, about a quarter of full volume
  pads      one panel for each of the four pads: there or not, buttons, left stick, both triggers
  A         saves: 64 KB in 16 pieces over about a second, each word the save's number, so that a save that was
            cut off is seen. It is read again at the start: "save 3 is whole", "save 3 is BROKEN", "no save"
  LB, RB    this pad's motors on, off
  Start     ends the program

Everything in it is ours: the code is written in this file with the assembler in ppc_asm.py, the letters are drawn
below. No SDK, header or library of the console's maker is used. The file format and the system calls (their
numbers, arguments and structures) are as ReXGlue (BSD-3-Clause, https://github.com/rexglue/rexglue-sdk) and the
Xenia project it grew out of document them. The places for signatures, digests and keys stay empty: a real console
would refuse the program, ReXGlue and RecompArch don't look at them.
"""
import argparse
import math
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ppc_asm import Asm, high, low   # noqa: E402

TITLE_ID = 0x52410001        # "RA", 1: a made-up number no publisher has
IMAGE = 0x82000000
PAGE = 0x10000
CODE, DATA = IMAGE + PAGE, IMAGE + 2 * PAGE
PDATA = IMAGE + 0x1000       # (in the first page, behind the PE header)
WIDTH, HEIGHT = 1280, 720
SAVE_BLOCK, SAVE_BLOCKS = 0x1000, 16

KERNEL, XAM = 'xboxkrnl.exe', 'xam.xex'
IMPORTS = {                  # name: (library, number)
    'DbgPrint': (KERNEL, 0x03), 'KeDelayExecutionThread': (KERNEL, 0x5A),
    'MmAllocatePhysicalMemoryEx': (KERNEL, 0xBA), 'MmGetPhysicalAddress': (KERNEL, 0xBE),
    'NtClose': (KERNEL, 0xCF), 'NtCreateFile': (KERNEL, 0xD2), 'NtReadFile': (KERNEL, 0xF0), 'NtWriteFile': (KERNEL, 0xFF),
    'VdEnableRingBufferRPtrWriteBack': (KERNEL, 0x1B6), 'VdInitializeEngines': (KERNEL, 0x1C2),
    'VdInitializeRingBuffer': (KERNEL, 0x1C3), 'VdSetGraphicsInterruptCallback': (KERNEL, 0x1D5), 'VdSwap': (KERNEL, 0x25B),
    'XAudioRegisterRenderDriverClient': (KERNEL, 0x1F3), 'XAudioUnregisterRenderDriverClient': (KERNEL, 0x1F4),
    'XAudioSubmitRenderDriverFrame': (KERNEL, 0x1F5),
    'XamInputGetState': (XAM, 0x191), 'XamInputSetState': (XAM, 0x192), 'XamLoaderTerminateTitle': (XAM, 0x1A9),
    'XamContentCreateEx': (XAM, 0x259), 'XamContentClose': (XAM, 0x25A),
}

# The letters, five squares wide and seven high, a row per number, the leftmost square the highest bit
LETTERS = {
    'A': '0E11111F111111', 'B': '1E11111E11111E', 'C': '0E11101010110E', 'D': '1E11111111111E', 'E': '1F10101E10101F',
    'F': '1F10101E101010', 'G': '0E11101711110E', 'H': '1111111F111111', 'I': '0E04040404040E', 'J': '0101010101110E',
    'K': '11121418141211', 'L': '1010101010101F', 'M': '111B1515111111', 'N': '11191513111111', 'O': '0E11111111110E',
    'P': '1E11111E101010', 'Q': '0E11111115120D', 'R': '1E11111E141211', 'S': '0F10100E01011E', 'T': '1F040404040404',
    'U': '1111111111110E', 'V': '11111111110A04', 'W': '11111115151B11', 'X': '11110A040A1111', 'Y': '11110A04040404',
    'Z': '1F01020408101F', '0': '0E11131519110E', '1': '040C040404040E', '2': '0E11010204081F', '3': '1E01010E01011E',
    '4': '02060A121F0202', '5': '1F101E0101110E', '6': '0608101E11110E', '7': '1F010204040404', '8': '0E11110E11110E',
    '9': '0E11110F01020C', ':': '00040000040000', '.': '00000000000C0C', '-': '0000001F000000',
}

WHITE, YELLOW, DARK, GREY = 0xFFFFFFFF, 0xFFFFE040, 0xFF181818, 0xFF404040
PAD_COLOURS = (0xFFB03030, 0xFF3050C0, 0xFF308040, 0xFF806020)


class Data:
    """The program's data: named places, big-endian"""

    def __init__(self, base):
        self.base, self.bytes, self.at, self.known = base, bytearray(), {}, {}

    def add(self, name, content, align=4):
        while len(self.bytes) % align:
            self.bytes.append(0)
        self.at[name] = self.base + len(self.bytes)
        self.bytes += content
        return self.at[name]

    def words(self, name, *values):
        return self.add(name, struct.pack(f'>{len(values)}I', *(v & 0xFFFFFFFF for v in values)))

    def text(self, value):
        if value not in self.known:
            self.known[value] = self.add(f'text {len(self.known)}', value.encode('ascii') + b'\0')
        return self.known[value]

    def __getitem__(self, name):
        return self.at[name]


def tone(periods):
    """One block for the sound: 256 samples of six channels one after the other, 32-bit floats at 48 kHz"""
    wave = [0.25 * math.sin(2 * math.pi * periods * n / 256) for n in range(256)]
    return struct.pack('>1536f', *(wave * 2 + [0.0] * (256 * 4)))   # (front left and right only)


def program_data(auto):
    # the texts and the save's two buffers (empty at the start) lie behind the part with a name for everything
    d = Data(DATA)
    texts = Data(DATA + 0x8000)
    d.text, d.texts = texts.text, texts
    d.at['save written'] = DATA + 0x9000
    d.at['save read'] = DATA + 0x9000 + SAVE_BLOCK
    d.words('auto', int(auto))
    for name in ('vblanks', 'vblanks seen', 'frame', 'ring', 'ring at', 'write back', 'screen', 'which screen', 'driver', 'blocks',
                 'save number', 'save state', 'handle', 'pads there', 'buttons before', 'ask save', 'ask end'):
        d.words(name, 0)
    d.words('save piece', -1)
    d.words('screens', 0, 0)
    d.words('pads', *[0] * 16)
    d.words('pads before', *[0] * 16)   # (each one's buttons a frame ago, as far apart as the states above)
    d.words('pad colours', *PAD_COLOURS)
    d.words('motors on', 0x80008000)   # (both at half their strength)
    d.words('motors off', 0)
    d.words('status', 0, 0)          # (what a file call did: its result, then how many bytes)
    d.at['bytes'] = d['status'] + 4
    d.words('number', 0, 0, 0, 0)
    d.words('width', WIDTH)
    d.words('height', HEIGHT)
    d.words('format', 6)            # (8, 8, 8, 8)
    d.words('colour space', 0)
    # What the graphics chip is told about the picture (xenos::TextureFetch, six words): a texture, 1280 pixels a row
    # (in units of 32), not tiled; its format, its bytes swapped in each word (the address is added); its size less 1;
    # which part of a word is red, green, blue and alpha; nothing; two dimensions
    d.words('picture', WIDTH // 32 << 22 | 2, 6 | 2 << 6, (HEIGHT - 1) << 13 | (WIDTH - 1), (2 | 1 << 3 | 0 << 6 | 3 << 9) << 1, 0, 1 << 9)
    d.add('a millisecond', struct.pack('>q', -10000), 8)
    d.add('offset 0', struct.pack('>q', 0), 8)
    d.words('sound client', 0, 0)   # (the function's address, then its argument: filled in at the start)
    d.words('two tones', d.add('low tone', tone(2), 16), d.add('high tone', tone(4), 16))
    # the save: a container of the first storage device, of the type "saved game" (1), and the file in it
    d.words('container', 1, 1)
    d.add('container name', 'RecompArch test save'.encode('utf-16-be').ljust(256, b'\0'), 1)
    d.add('container file', b'OWNTEST'.ljust(44, b'\0'), 1)
    path = b'save:\\data.bin'
    d.words('path', len(path) << 16 | len(path) + 1, d.text(path.decode()))
    d.words('path object', 0, d['path'], 0x40)
    d.add('letters', b''.join(bytes.fromhex(LETTERS.get(chr(c), '0' * 14)) + b'\0' for c in range(0x20, 0x60)))
    return d


def program_code(d):
    a = Asm(CODE)
    call = a.call

    def r(n): return ('r', n)
    def m(name): return ('m', d[name])
    def say(text, *values): call('DbgPrint', d.text('owntest: ' + text + '\n'), *values)

    # ---------------------------------------------------------------- called by the system
    # the screen's blank (r3: 0) or the graphics chip's own interrupt (1)
    with a.function('blank', leaf=True):
        a.cmpwi(3, 0)
        a.bne(a.leave)
        a.lis(11, high(d['vblanks']))
        a.lwz(12, low(d['vblanks']), 11)
        a.addi(12, 12, 1)
        a.stw(12, low(d['vblanks']), 11)

    # the sound wants its next block (256 samples, so 187.5 times a second): another tone every 96 of them
    with a.function('sound'):
        a.get(3, d['blocks'])
        a.addi(4, 3, 1)
        a.put(4, d['blocks'])
        a.li(5, 96)
        a.divwu(3, 3, 5)
        a.rlwinm(3, 3, 2, 29, 29)           # (an odd one: the second tone)
        a.li(4, d['two tones'])
        a.lwzx(4, 4, 3)
        a.get(3, d['driver'])
        a.bl('XAudioSubmitRenderDriverFrame')

    # ---------------------------------------------------------------- drawing
    # fill(x, y, width, height, colour)
    with a.function('fill', leaf=True):
        a.get(11, d['screen'])
        a.mulli(12, 4, WIDTH * 4)
        a.add(11, 11, 12)
        a.slwi(3, 3, 2)
        a.add(11, 11, 3)
        a.cmpwi(5, 0)
        a.ble(a.leave)
        a.cmpwi(6, 0)
        a.ble(a.leave)
        row = a.label()
        a.mtctr(5)
        a.addi(12, 11, -4)
        pixel = a.label()
        a.stwu(7, 4, 12)
        a.bdnz(pixel)
        a.addi(11, 11, WIDTH * 4)
        a.addi(6, 6, -1)
        a.cmpwi(6, 0)
        a.bgt(row)

    # write(x, y, text, size, colour): r31 the text, r30 x, r29 y, r28 size, r27 colour, r26 the letter, r25 row, r24 its squares, r23 column
    with a.function('write', saves=9):
        a.mr(30, 3), a.mr(29, 4), a.mr(31, 5), a.mr(28, 6), a.mr(27, 7)
        letter = a.label()
        a.lbz(3, 0, 31)
        a.cmpwi(3, 0)
        a.beq(a.leave)
        a.addi(31, 31, 1)
        a.addi(3, 3, -0x20)
        a.slwi(3, 3, 3)
        a.li(26, d['letters'])
        a.add(26, 26, 3)
        a.li(25, 0)
        row = a.label()
        a.add(3, 26, 25)
        a.lbz(24, 0, 3)
        a.li(23, 0)
        column = a.label()
        a.li(3, 16)
        a.srw(3, 3, 23)
        a.and_(3, 3, 24)
        a.cmpwi(3, 0)
        empty = a.new_label()
        a.beq(empty)
        a.mullw(3, 23, 28)
        a.add(3, 3, 30)
        a.mullw(4, 25, 28)
        a.add(4, 4, 29)
        a.mr(5, 28), a.mr(6, 28), a.mr(7, 27)
        a.bl('fill')
        a.label(empty)
        a.addi(23, 23, 1)
        a.cmpwi(23, 5)
        a.blt(column)
        a.addi(25, 25, 1)
        a.cmpwi(25, 7)
        a.blt(row)
        a.mulli(3, 28, 6)
        a.add(30, 30, 3)
        a.b(letter)

    # write_number(x, y, number, size, colour): its digits from the last one back, then as a text
    with a.function('write_number'):
        a.li(11, d['number'] + 15)
        a.li(10, 10)
        digit = a.label()
        a.divwu(9, 5, 10)
        a.mullw(8, 9, 10)
        a.sub(8, 5, 8)
        a.addi(8, 8, 0x30)
        a.addi(11, 11, -1)
        a.stb(8, 0, 11)
        a.mr(5, 9)
        a.cmpwi(5, 0)
        a.bne(digit)
        a.mr(5, 11)
        a.bl('write')

    # ---------------------------------------------------------------- the save
    # open_save(how to open the container, access, how to open the file): 0, or what the system answered. r31 access, r30 the file's
    with a.function('open_save', saves=3):
        a.mr(29, 3), a.mr(31, 4), a.mr(30, 5)
        call('XamContentCreateEx', 0, d.text('save'), d['container'], r(29), 0, 0, 0, 0, 0)
        a.cmpwi(3, 0)
        a.bne(a.leave)
        # (0x60: a file, read and written at once, not in the background)
        call('NtCreateFile', d['handle'], r(31), d['path object'], d['status'], 0, 0x80, 0, r(30), 0x60)
        a.cmpwi(3, 0)
        a.beq(a.leave)
        a.mr(31, 3)
        call('XamContentClose', d.text('save'), 0)
        a.mr(3, 31)

    with a.function('close_save'):
        call('NtClose', m('handle'))
        call('XamContentClose', d.text('save'), 0)

    # read_save(): whole when all 64 KB are there and every word is the same number
    with a.function('read_save', saves=1):
        a.li(3, 0)
        a.put(3, d['save state'])
        a.li(3, 3), a.li(4, 0x80100000), a.li(5, 1)      # (both must be there; reading)
        a.bl('open_save')
        a.cmpwi(3, 0)
        there = a.new_label()
        a.beq(there)
        say('no save')
        a.b(a.leave)
        a.label(there)
        a.li(3, 0)
        a.put(3, d['bytes'])
        call('NtReadFile', m('handle'), 0, 0, 0, d['status'], d['save read'], SAVE_BLOCK * SAVE_BLOCKS, d['offset 0'])
        a.bl('close_save')
        a.get(31, d['save read'])
        a.put(31, d['save number'])
        broken = a.new_label()
        a.get(3, d['bytes'])
        a.li(4, SAVE_BLOCK * SAVE_BLOCKS)
        a.cmpw(3, 4)
        a.bne(broken)
        a.li(3, SAVE_BLOCK * SAVE_BLOCKS // 4)
        a.mtctr(3)
        a.li(4, d['save read'] - 4)
        word = a.label()
        a.lwz(5, 4, 4)
        a.addi(4, 4, 4)
        a.cmpw(5, 31)
        a.bne(broken)
        a.bdnz(word)
        a.li(3, 1)
        a.put(3, d['save state'])
        say('save %d is whole', r(31))
        a.b(a.leave)
        a.label(broken)
        a.li(3, 2)
        a.put(3, d['save state'])
        say('save %d is BROKEN (%d bytes)', r(31), m('bytes'))

    # save_step(): called every frame; r31 the piece that is next (-1: no save is being made)
    with a.function('save_step', saves=2):
        a.get(31, d['save piece'])
        a.cmpwi(31, 0)
        going = a.new_label()
        a.bge(going)
        a.get(3, d['ask save'])
        a.cmpwi(3, 0)
        a.beq(a.leave)
        a.li(3, 0)
        a.put(3, d['ask save'])
        a.get(30, d['save number'])
        a.addi(30, 30, 1)
        a.put(30, d['save number'])
        a.li(3, SAVE_BLOCK // 4)
        a.mtctr(3)
        a.li(4, d['save written'] - 4)
        word = a.label()
        a.stwu(30, 4, 4)
        a.bdnz(word)
        a.li(3, 4), a.li(4, 0x40100000), a.li(5, 5)      # (made when they aren't there, the file emptied; writing)
        a.bl('open_save')
        a.cmpwi(3, 0)
        opened = a.new_label()
        a.beq(opened)
        a.mr(31, 3)
        say('save %d could not be made: %08X', r(30), r(31))
        a.b(a.leave)
        a.label(opened)
        say('save %d begins', r(30))
        a.li(3, 0)
        a.put(3, d['save piece'])
        a.b(a.leave)
        a.label(going)
        # a piece every four frames
        a.get(3, d['frame'])
        a.andi(3, 3, 3)
        a.bne(a.leave)
        a.cmpwi(31, SAVE_BLOCKS)
        done = a.new_label()
        a.beq(done)
        call('NtWriteFile', m('handle'), 0, 0, 0, d['status'], d['save written'], SAVE_BLOCK, 0)
        a.addi(31, 31, 1)
        a.put(31, d['save piece'])
        a.b(a.leave)
        a.label(done)
        a.bl('close_save')
        a.li(3, -1)
        a.put(3, d['save piece'])
        say('save %d is written', m('save number'))
        a.bl('read_save')

    # ---------------------------------------------------------------- the pads
    # r31 the pad, r30 its bit, r29 its state, r28 all buttons held now, r27 what this pad pressed since the last frame
    with a.function('pads', saves=5):
        before = d['pads before'] - d['pads']
        a.li(31, 0), a.li(30, 1), a.li(29, d['pads']), a.li(28, 0)
        pad = a.label()
        call('XamInputGetState', r(31), 1, r(29))
        a.get(4, d['pads there'])
        a.and_(5, 4, 30)
        a.cmpwi(3, 0)
        gone, known, next_pad = a.new_label(), a.new_label(), a.new_label()
        a.bne(gone)
        a.lhz(3, 4, 29)
        a.or_(28, 28, 3)
        a.lwz(6, before, 29)
        a.stw(3, before, 29)
        a.andc(27, 3, 6)
        a.cmpwi(5, 0)
        a.bne(known)
        a.or_(4, 4, 30)
        a.put(4, d['pads there'])
        a.addi(3, 31, 1)
        a.mr(4, 3)
        a.li(3, d.text('owntest: pad %d is there\n'))
        a.bl('DbgPrint')
        a.label(known)
        a.cmpwi(27, 0)
        a.beq(next_pad)
        a.addi(4, 31, 1)
        a.mr(5, 27)
        a.li(3, d.text('owntest: pad %d presses %04X\n'))
        a.bl('DbgPrint')
        for button, motors in ((0x100, 'motors on'), (0x200, 'motors off')):
            other = a.new_label()
            a.andi(3, 27, button)
            a.beq(other)
            call('XamInputSetState', r(31), 0, d[motors])
            a.label(other)
        a.b(next_pad)
        a.label(gone)
        a.cmpwi(5, 0)
        a.beq(next_pad)
        a.andc(4, 4, 30)
        a.put(4, d['pads there'])
        a.addi(4, 31, 1)
        a.li(3, d.text('owntest: pad %d is gone\n'))
        a.bl('DbgPrint')
        a.label(next_pad)
        a.slwi(30, 30, 1)
        a.addi(29, 29, 16)
        a.addi(31, 31, 1)
        a.cmpwi(31, 4)
        a.blt(pad)
        # what was pressed since the last frame
        a.get(3, d['buttons before'])
        a.put(28, d['buttons before'])
        a.andc(28, 28, 3)
        a.andi(3, 28, 0x1000)
        no_a = a.new_label()
        a.beq(no_a)
        a.li(3, 1)
        a.put(3, d['ask save'])
        a.label(no_a)
        a.andi(3, 28, 0x10)
        a.beq(a.leave)
        a.li(3, 1)
        a.put(3, d['ask end'])

    # draw_pad(pad): r31 the pad, r30 x, r29 its state, r28 a counter
    with a.function('draw_pad', saves=4):
        a.mr(31, 3)
        a.mulli(30, 31, 300)
        a.addi(30, 30, 40)
        a.slwi(29, 31, 4)
        a.li(3, d['pads'])
        a.add(29, 29, 3)
        a.get(28, d['pads there'])
        a.srw(28, 28, 31)
        a.andi(28, 28, 1)
        a.li(7, GREY)
        dull = a.new_label()
        a.beq(dull)
        a.li(3, d['pad colours'])
        a.slwi(4, 31, 2)
        a.lwzx(7, 3, 4)
        a.label(dull)
        a.mr(3, 30), a.li(4, 290), a.li(5, 280), a.li(6, 380)
        a.bl('fill')
        a.addi(3, 30, 12), a.li(4, 302), a.li(5, d.text('PAD')), a.li(6, 4), a.li(7, WHITE)
        a.bl('write')
        a.addi(3, 30, 108), a.li(4, 302), a.addi(5, 31, 1), a.li(6, 4), a.li(7, WHITE)
        a.bl('write_number')
        a.cmpwi(28, 0)
        there = a.new_label()
        a.bne(there)
        a.addi(3, 30, 12), a.li(4, 360), a.li(5, d.text('NOT THERE')), a.li(6, 4), a.li(7, WHITE)
        a.bl('write')
        a.b(a.leave)
        a.label(there)
        # the sixteen buttons' bits, the lowest on the left
        a.li(28, 0)
        bit = a.label()
        a.lhz(3, 4, 29)
        a.srw(3, 3, 28)
        a.andi(3, 3, 1)
        a.li(7, DARK)
        up = a.new_label()
        a.beq(up)
        a.li(7, YELLOW)
        a.label(up)
        a.slwi(3, 28, 4)
        a.add(3, 3, 30)
        a.addi(3, 3, 12), a.li(4, 350), a.li(5, 12), a.li(6, 24)
        a.bl('fill')
        a.addi(28, 28, 1)
        a.cmpwi(28, 16)
        a.blt(bit)
        # the left stick, up is up
        a.addi(3, 30, 20), a.li(4, 400), a.li(5, 144), a.li(6, 144), a.li(7, DARK)
        a.bl('fill')
        a.lha(3, 8, 29)
        a.srawi(3, 3, 9)
        a.add(3, 3, 30)
        a.addi(3, 3, 20 + 64)
        a.lha(4, 10, 29)
        a.srawi(4, 4, 9)
        a.li(5, 400 + 64)
        a.sub(4, 5, 4)
        a.li(5, 16), a.li(6, 16), a.li(7, YELLOW)
        a.bl('fill')
        # the triggers
        for offset, x in ((6, 190), (7, 230)):
            a.addi(3, 30, x), a.li(4, 400), a.lbz(6, offset, 29), a.srwi(6, 6, 1), a.addi(6, 6, 4), a.li(5, 28), a.li(7, YELLOW)
            a.bl('fill')

    # ---------------------------------------------------------------- one picture
    with a.function('draw', saves=1):
        a.get(31, d['frame'])
        a.andi(3, 31, 0xFF)          # (the background: blue up and down again in 256 frames)
        a.cmpwi(3, 0x80)
        rising = a.new_label()
        a.blt(rising)
        a.li(4, 0xFF)
        a.sub(3, 4, 3)
        a.label(rising)
        a.li(7, 0xFF002000)
        a.or_(7, 7, 3)
        a.li(3, 0), a.li(4, 0), a.li(5, WIDTH), a.li(6, HEIGHT)
        a.bl('fill')
        call('write', 40, 24, d.text('RECOMPARCH TEST PROGRAM'), 6, WHITE)
        call('write', 40, 90, d.text('FRAME'), 4, WHITE)
        call('write_number', 190, 90, r(31), 4, YELLOW)
        call('write', 640, 90, d.text('SOUND'), 4, WHITE)
        call('write_number', 790, 90, m('blocks'), 4, YELLOW)
        call('write', 40, 140, d.text('SAVE'), 4, WHITE)
        call('write_number', 190, 140, m('save number'), 4, YELLOW)
        a.get(3, d['save piece'])
        a.cmpwi(3, 0)
        told = a.new_label()
        a.li(5, d.text('IS BEING WRITTEN'))
        a.bge(told)
        a.get(3, d['save state'])
        a.li(5, d.text('IS WHOLE'))
        a.cmpwi(3, 1)
        a.beq(told)
        a.li(5, d.text('IS BROKEN'))
        a.cmpwi(3, 2)
        a.beq(told)
        a.li(5, d.text('NONE YET'))
        a.label(told)
        a.li(3, 340), a.li(4, 140), a.li(6, 4), a.li(7, WHITE)
        a.bl('write')
        a.slwi(3, 31, 2)             # (the square: four pixels a frame)
        a.li(4, WIDTH - 60)
        a.divwu(5, 3, 4)
        a.mullw(5, 5, 4)
        a.sub(3, 3, 5)
        a.li(4, 200), a.li(5, 60), a.li(6, 60), a.li(7, YELLOW)
        a.bl('fill')
        for pad in range(4):
            call('draw_pad', pad)

    # show(): hands the picture over: the system writes the graphics chip's commands (64 words) into the ring, and
    # the chip is told how far it may read
    with a.function('show', saves=1):
        a.get(3, d['screen'])
        a.ori(4, 3, 6 | 2 << 6)
        a.put(4, d['picture'] + 4)
        a.get(31, d['ring at'])
        a.slwi(4, 31, 2)
        a.get(3, d['ring'])
        a.add(3, 3, 4)
        for n, value in enumerate((d['picture'], 0, 0, 0, d['screen'], d['format'], d['colour space'])):
            a.li(4 + n, value)
        for n, value in enumerate((d['width'], d['height'])):
            a.li(11, value)
            a.std(11, 0x50 + 8 * n, 1)
        a.bl('VdSwap')
        a.addi(31, 31, 64)
        a.rlwinm(31, 31, 0, 18, 31)  # (the ring is 0x4000 words long)
        a.put(31, d['ring at'])
        a.eieio()
        a.lis(12, 0x7FC8)            # (the chip's register "write pointer", 0x1C5)
        a.stw(31, 0x1C5 * 4, 12)
        a.eieio()
        a.get(3, d['which screen'])  # the other of the two pictures is drawn next
        a.li(4, 1)
        a.sub(3, 4, 3)
        a.put(3, d['which screen'])
        a.slwi(3, 3, 2)
        a.li(4, d['screens'])
        a.lwzx(3, 4, 3)
        a.put(3, d['screen'])

    # next_blank(): waits for the screen's next blank, 50 ms at most
    with a.function('next_blank', saves=1):
        a.li(31, 50)
        look = a.label()
        a.get(3, d['vblanks'])
        a.get(4, d['vblanks seen'])
        a.cmpw(3, 4)
        come = a.new_label()
        a.bne(come)
        call('KeDelayExecutionThread', 1, 0, d['a millisecond'])
        a.addi(31, 31, -1)
        a.cmpwi(31, 0)
        a.bgt(look)
        a.get(3, d['vblanks'])
        a.label(come)
        a.put(3, d['vblanks seen'])

    # ---------------------------------------------------------------- the program
    with a.function('main', saves=1):
        say('starts')
        # memory the graphics chip can read (0x20000404: read and write, write-combined, in large pages)
        call('MmAllocatePhysicalMemoryEx', 0, PAGE, 0x20000404, 0, 0xFFFFFFFF, 0)
        a.put(3, d['ring'])
        call('MmAllocatePhysicalMemoryEx', 0, PAGE, 0x20000404, 0, 0xFFFFFFFF, 0)
        a.put(3, d['write back'])
        for n in range(2):
            call('MmAllocatePhysicalMemoryEx', 0, WIDTH * HEIGHT * 4, 0x20000404, 0, 0xFFFFFFFF, 0)
            a.put(3, d['screens'] + 4 * n)
        a.get(3, d['screens'])
        a.put(3, d['screen'])
        call('VdInitializeEngines', 0x4F810000, 0, 0, 0, 0)
        a.address(3, 'blank')
        a.li(4, 0)
        a.bl('VdSetGraphicsInterruptCallback')
        call('MmGetPhysicalAddress', m('ring'))
        a.li(4, 13)                  # (2 to the 13th pieces of 8 bytes)
        a.bl('VdInitializeRingBuffer')
        call('MmGetPhysicalAddress', m('write back'))
        a.li(4, 6)
        a.bl('VdEnableRingBufferRPtrWriteBack')
        a.bl('read_save')
        a.address(3, 'sound')
        a.put(3, d['sound client'])
        call('XAudioRegisterRenderDriverClient', d['sound client'], d['driver'])
        frame = a.label()
        a.bl('next_blank')
        a.bl('pads')
        a.bl('save_step')
        a.bl('draw')
        a.bl('show')
        a.get(31, d['frame'])
        a.addi(31, 31, 1)
        a.put(31, d['frame'])
        a.li(4, 300)
        a.divwu(3, 31, 4)
        a.mullw(3, 3, 4)
        a.cmpw(3, 31)
        quiet = a.new_label()
        a.bne(quiet)
        say('%d pictures, %d blocks of sound', r(31), m('blocks'))
        a.label(quiet)
        # The next picture is drawn where the last but one was: only once the chip has read all it was told (it notes
        # how far it is in the "write back" word), a tenth of a second at most. Else a slow card shows half of one
        a.li(31, 100)
        reads = a.label()
        a.get(3, d['write back'])
        a.lwz(3, 0, 3)
        a.get(4, d['ring at'])
        a.cmpw(3, 4)
        through = a.new_label()
        a.beq(through)
        call('KeDelayExecutionThread', 1, 0, d['a millisecond'])
        a.addi(31, 31, -1)
        a.cmpwi(31, 0)
        a.bgt(reads)
        a.label(through)
        a.get(31, d['frame'])
        # by itself (--auto): a save after a second, the end after four
        by_hand = a.new_label()
        a.get(3, d['auto'])
        a.cmpwi(3, 0)
        a.beq(by_hand)
        a.cmpwi(31, 60)
        not_yet = a.new_label()
        a.bne(not_yet)
        a.li(3, 1)
        a.put(3, d['ask save'])
        a.label(not_yet)
        a.cmpwi(31, 240)
        a.bne(by_hand)
        a.li(3, 1)
        a.put(3, d['ask end'])
        a.label(by_hand)
        a.get(3, d['ask end'])
        a.cmpwi(3, 0)
        a.beq(frame)
        a.get(3, d['save piece'])    # (never in the middle of a save)
        a.cmpwi(3, 0)
        a.bge(frame)
        say('ends after %d pictures', r(31))
        call('XAudioUnregisterRenderDriverClient', m('driver'))
        a.bl('XamLoaderTerminateTitle')

    return a


def link(auto):
    """(code, data, functions, import records of each library, the start's address). Each call into the system is four
    words at the code's end, which the loader knows by the first two, and a word in the data."""
    d = program_data(auto)
    numbers = d.words('imports', *(number for _, number in IMPORTS.values()))
    a = program_code(d)
    records = {KERNEL: [], XAM: []}
    for n, (name, (library, number)) in enumerate(IMPORTS.items()):
        a.label(name)
        records[library] += [numbers + 4 * n, a.labels[name]]
        a.emit(0x01000000 | number)
        a.emit(0x02000000 | number)
        a.mtctr(11)
        a.bctr()
    code = a.finish()
    if len(d.bytes) > 0x8000 or len(d.texts.bytes) > 0x1000 or len(code) > PAGE:
        sys.exit('make_program: the program has outgrown its places')
    return code, bytes(d.bytes).ljust(0x8000, b'\0') + bytes(d.texts.bytes), a.functions, records, a.labels['main']


def pe_header(code, data, pdata):
    """The first page: what a Windows program of 32 bits begins with, as every Xbox 360 image does (little-endian)"""
    sections = [(b'.pdata', PDATA, len(pdata), 0x40000040), (b'.text', CODE, len(code), 0x60000020), (b'.data', DATA, 3 * PAGE, 0xC0000040)]
    dos = b'MZ\x90\0'.ljust(0x3C, b'\0') + struct.pack('<I', 0x40)
    # 0x01F2 is the machine an Xbox 360 image names: ReXGlue's loader (src/filesystem/xex.cpp) takes no other. Microsoft's
    # public list of machines (learn.microsoft.com, "PE Format") ends for PowerPC at 0x1F0 and 0x1F1 and doesn't have it
    file_header = b'PE\0\0' + struct.pack('<HHIIIHH', 0x01F2, len(sections), 0, 0, 0, 0xE0, 0x0102)
    optional = struct.pack('<HBBIIIIII', 0x10B, 0, 0, len(code), len(data), 0, CODE - IMAGE, CODE - IMAGE, DATA - IMAGE)
    optional += struct.pack('<III6HIIIIHHIIIIII', IMAGE, PAGE, 0x200, 0, 0, 0, 0, 0, 0, 0, 5 * PAGE, 0x400, 0, 14, 0, 0x40000, 0x1000, 0x100000, 0x1000, 0, 16)
    directories = [(0, 0)] * 16
    directories[3] = (PDATA - IMAGE, len(pdata))
    optional += b''.join(struct.pack('<II', *x) for x in directories)
    table = b''.join(name.ljust(8, b'\0') + struct.pack('<IIII', size, at - IMAGE, size, at - IMAGE) + bytes(12) + struct.pack('<I', flags)
                     for name, at, size, flags in sections)
    return dos + file_header + optional + table


def xex(code, data, functions, records, start):
    """The file: the header (big-endian), then the image without the zeros at its end"""
    # the exception table: each function's address, its length and how much of it is its beginning
    pdata = b''.join(struct.pack('>II', at, 1 << 30 | length << 8 | prologue) for _, at, length, prologue in functions)
    image = bytearray(PAGE * 2 + len(data))
    head = pe_header(code, data, pdata)
    image[:len(head)] = head
    image[PDATA - IMAGE:PDATA - IMAGE + len(pdata)] = pdata
    image[CODE - IMAGE:CODE - IMAGE + len(code)] = code
    image[DATA - IMAGE:] = data
    size = 5 * PAGE

    names = b''.join(n.encode() + bytes(4 - len(n) % 4) for n in records)
    libraries = b''
    for index, (name, addresses) in enumerate(records.items()):
        libraries += struct.pack('>I20xIIIHH', 0x28 + 4 * len(addresses), 0, 0, 0, index, len(addresses)) + struct.pack(f'>{len(addresses)}I', *addresses)
    imports = struct.pack('>II', len(names), len(records)) + names + libraries
    blocks = {   # (a key whose last byte is 0 holds its value itself, any other the place of its block)
        0x000003FF: struct.pack('>IHHII', 16, 0, 1, len(image), size - len(image)),   # not encrypted; the image, then zeros
        0x00010100: start,
        0x00010201: IMAGE,
        0x000103FF: struct.pack('>I', len(imports) + 4) + imports,
        0x00020200: 0x40000,                                                          # the stack
        0x00040006: struct.pack('>IIIIBBBBI', 0, 0, 0, TITLE_ID, 0, 0, 1, 1, 0),      # the title's number, disc 1 of 1
    }
    at = 0x18 + 8 * len(blocks)
    table, rest = b'', b''
    for key, value in blocks.items():
        if isinstance(value, bytes):
            table += struct.pack('>II', key, at + len(rest))
            rest += value
        else:
            table += struct.pack('>II', key, value)
    security = at + len(rest)
    # the pages (64 KB): one that is only read, one with code, three with data. Signature, digests and key: empty
    pages = [(1, 3), (1, 1), (3, 2)]
    info = bytearray(0x184)
    struct.pack_into('>II', info, 0, len(info) + 0x18 * len(pages), size)
    struct.pack_into('>III', info, 0x108, 0x174, 0, IMAGE)
    struct.pack_into('>II', info, 0x178, 0xFFFFFFFF, 0xFFFFFFFF)                      # every region, every kind of medium
    struct.pack_into('>I', info, 0x180, len(pages))
    info += b''.join(struct.pack('>I20x', count << 4 | kind) for count, kind in pages)
    header = 0x1000
    out = b'XEX2' + struct.pack('>IIIII', 1, header, 0, security, len(blocks)) + table + rest + bytes(info)
    if len(out) > header:
        sys.exit('make_program: the header has outgrown its place')
    return out.ljust(header, b'\0') + bytes(image)


def make(auto=False):
    return xex(*link(auto))


def disc(program):
    """A disc image with that one file in it: the file system's description in sector 32 (as runtime/install/xbox_disc.cpp
    reads it), the root folder in 33, the file from 34 on"""
    sector = 2048
    name = b'default.xex'
    entry = struct.pack('<HHIIBB', 0, 0, 34, len(program), 0x80, len(name)) + name     # (no other entry before or after it)
    magic = b'MICROSOFT*XBOX*MEDIA'                                                    # (what the format begins and ends with)
    volume = (magic + struct.pack('<II', 33, sector)).ljust(0x7EC, b'\0') + magic
    image = bytes(32 * sector) + volume + entry.ljust(sector, b'\xFF') + program
    return image.ljust(-(-len(image) // sector) * sector, b'\0')


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('folder', help='where the file goes (made when it is not there)')
    p.add_argument('--auto', action='store_true', help='saves by itself after a second and ends after four')
    p.add_argument('--iso', action='store_true', help='x360-test.iso, a disc image, instead of default.xex')
    args = p.parse_args()
    os.makedirs(args.folder, exist_ok=True)
    path = os.path.join(args.folder, 'x360-test.iso' if args.iso else 'default.xex')
    with open(path, 'wb') as f:
        f.write(disc(make(args.auto)) if args.iso else make(args.auto))
    print(path)


if __name__ == '__main__':
    main()
