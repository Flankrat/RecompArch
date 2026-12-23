# SPDX-License-Identifier: GPL-3.0-or-later
"""The Wii U as the program sees it: runtime/cafe built as the family library, a made-up game built by
tools/build_cafe_game.py into a folder, both played by a made-up hub (tools/cafe_test/family_main.cpp). The game
writes on both screens until it is told to leave, and says which buttons it was given. A second one saves, and
is ended or ends itself in the middle of it.

  python -m unittest discover -s tools/tests -p test_cafe_family.py -v
"""
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.dirname(HERE), HERE]
import build_cafe_game                                  # noqa: E402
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


def game_file(slow=False):
    """slow: when it is asked to save, it takes three seconds."""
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
    a.code(m.li(3, 0), m.lis(4, 15), m.ori(4, 4, 0xCE61))        # a sixtieth of a second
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
        sources = [*glob.glob(os.path.join(RUNTIME, 'cafe', '**', '*.cpp'), recursive=True),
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
        self.assertEqual(status, len(told), lines)               # (the hub counts what the player is told)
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
        self.cut_off(image, saves, 'was kept')                   # (just now: the new one may have been about to come)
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

    def test_stopped_before_it_began(self):
        status, lines = self.play('--stop-early=before')
        self.assertEqual(status, 0, lines)
        self.assertEqual([line for line in lines if line.startswith(('stop', 'pictures', '[info]'))], ['stop: 0', 'pictures: 0, last 0 x 0'])

    def test_stopped_while_it_is_being_loaded(self):
        for _ in range(3):
            status, lines = self.play('--stop-early=loading')
            self.assertEqual(status, 0, lines)
            self.assertIn('[info] the game ended itself (5)', lines)     # (it was told, and left: not ended by force)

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
