# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/n3ds/unpack.py and tools/build_n3ds_game.py: a made-up 3DS program of a few instructions, as homebrew (.3dsx), as a
.cxi and as a card image, is taken apart, refused where it must be, and becomes a library that opens without any other library,
says which program it was made from and what its lists look like, and is only compiled again where something changed.
Building is skipped on a computer without clang and lld.
"""
import ctypes
import hashlib
import os
import struct
import sys
import tempfile
import tracemalloc
import types
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..'))
sys.path.insert(0, os.path.join(HERE, '..', 'library_cores'))
import build_game_dll  # noqa: E402
import build_n3ds_game  # noqa: E402
import core_n3ds  # noqa: E402
from n3ds import unpack  # noqa: E402

# our own: add the numbers 1 to 5, ask the system (svc 3: the program ends)
CODE = struct.pack('<8I', 0xE3A00000,       # mov r0, #0
                   0xE3A01005,              # mov r1, #5
                   0xE0800001,              # add r0, r0, r1
                   0xE2511001,              # subs r1, r1, #1
                   0x1AFFFFFC,              # bne (the add)
                   0xEF000003,              # svc 3
                   0xE12FFF1E,              # bx lr
                   0x00001004)              # an address: 4 bytes into the read-only data
CONSTANT, DATA = b'made up ', b'\x01\x02\x03\x04'
MOVED = CODE[:-4] + struct.pack('<I', 0x101004)


def homebrew(code=CODE):
    """A .3dsx: header, three table headers of two counts, the parts, one relocation: skip 7 words, patch 1"""
    head = b'3DSX' + struct.pack('<HHIIIIII', 0x20, 8, 0, 0, len(code), len(CONSTANT), len(DATA) + 8, 8)
    return head + struct.pack('<6I', 1, 0, 0, 0, 0, 0) + code + CONSTANT + DATA + struct.pack('<HH', 7, 1)


def with_files(files, layout=None):
    """A .cxi like card(), with a RomFS that holds these files ({name: bytes}). layout: (which part, which number, value) changes the memory layout"""
    out = bytearray(card())
    if layout:
        struct.pack_into('<I', out, 0x200 + 0x10 * (layout[0] + 1) + 4 * layout[1], layout[2])
        out[0x160:0x180] = hashlib.sha256(out[0x200:0x600]).digest()
    entries, contents = b'', b''
    for name, data in files.items():
        text = name.encode('utf-16-le')
        entries += struct.pack('<IIQQII', 0, 0xFFFFFFFF, len(contents), len(data), 0xFFFFFFFF, len(text)) + text + bytes(-len(text) % 4)
        contents += data + bytes(-len(data) % 16)
    head = struct.pack('<10I', 0x28, 0x28, 0, 0x28, 0, 0x28, 0, 0x28, len(entries), 0x28 + len(entries))
    romfs = b'IVFC' + bytes(0x1000 - 4) + head + entries + contents
    romfs += bytes(-len(romfs) % 0x200)
    struct.pack_into('<III', out, 0x1B0, len(out) // 0x200, len(romfs) // 0x200, 1)
    out[0x18F] &= ~2
    return bytes(out) + romfs


def make_sparse(f):
    """Windows gives a file all of its room at once unless it is told that the file is mostly a hole. (Where that isn't possible the
    test still runs, with the room it takes.)"""
    if os.name != 'nt':
        return
    import msvcrt
    call = ctypes.windll.kernel32.DeviceIoControl
    call.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_void_p]
    f.flush()
    call(msvcrt.get_osfhandle(f.fileno()), 0x900C4, None, 0, None, 0, ctypes.byref(ctypes.c_uint32()), None)      # FSCTL_SET_SPARSE


def room(path):
    """How much of the disk a file takes"""
    if os.name != 'nt':
        return os.stat(path).st_blocks * 512
    call = ctypes.windll.kernel32.GetCompressedFileSizeW
    call.argtypes, call.restype = [ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_uint32)], ctypes.c_uint32
    high = ctypes.c_uint32()
    low = call(path, ctypes.byref(high))
    return high.value << 32 | low


def packed(before, last, copies):
    """`before` as it is, then the three bytes `last` again and again: three plain bytes and copies of 18, in the console's
    compressed form, which is read from the end: a byte that says what the next eight things are, then those"""
    things = [last[2:], last[1:2], last[:1]] + [struct.pack('<H', 15 << 12)] * copies       # (15 + 3 bytes from 0 + 3 further back)
    body = b''
    for k in range(0, len(things), 8):
        kinds = sum(0x80 >> n for n, thing in enumerate(things[k:k + 8]) if len(thing) == 2)
        body = b''.join(reversed(things[k:k + 8])) + bytes([kinds]) + body
    size = len(body) + 8
    return before + body + struct.pack('<II', 8 << 24 | size, 3 + 18 * copies - size)


def card(encrypted=False, change=False):
    """A .cxi: header, extended header, ExeFS with the code"""
    pages = lambda b: b + bytes(-len(b) % 0x1000)
    code = pages(MOVED) + pages(CONSTANT) + DATA
    extended = bytearray(0x800)
    for i, (address, count, size) in enumerate(((0x100000, 1, len(MOVED)), (0x101000, 1, len(CONSTANT)), (0x102000, 1, len(DATA)))):
        struct.pack_into('<III', extended, 0x10 * (i + 1), address, count, size)
    struct.pack_into('<I', extended, 0x3C, 8)
    files = bytearray(0x200)
    struct.pack_into('<8sII', files, 0, b'.code', 0, len(code))
    files[0x1E0:0x200] = hashlib.sha256(code).digest()
    exefs = bytes(files) + code + bytes(-len(code) % 0x200)
    head = bytearray(0x200)
    head[0x100:0x104] = b'NCCH'
    head[0x160:0x180] = hashlib.sha256(extended[:0x400]).digest()
    struct.pack_into('<I', head, 0x180, 0x400)
    head[0x18D], head[0x18F] = 2, 2 | (0 if encrypted else 4)
    struct.pack_into('<III', head, 0x1A0, 5, len(exefs) // 0x200, 1)
    head[0x1C0:0x1E0] = hashlib.sha256(exefs[:0x200]).digest()
    out = bytearray(bytes(head) + bytes(extended) + exefs)
    if change:
        out[0xC00] ^= 1
    return bytes(out)


class TakeApart(unittest.TestCase):
    PARTS = [(0x100000, 0x1000, MOVED), (0x101000, 0x1000, CONSTANT)]

    def test_homebrew(self):
        got = unpack.take_apart(homebrew())
        self.assertEqual(got['parts'], self.PARTS + [(0x102000, 0x1000, DATA)])

    def test_card(self):
        want = self.PARTS + [(0x102000, 0x2000, DATA)]              # (with the page of zeros behind the data)
        self.assertEqual(unpack.take_apart(card())['parts'], want)
        image = bytearray(0x4000)
        image[0x100:0x104] = b'NCSD'
        struct.pack_into('<II', image, 0x120, 0x20, 0x100)
        self.assertEqual(unpack.take_apart(bytes(image) + card())['parts'], want)

    def test_not_marked_but_readable(self):
        self.assertEqual(unpack.take_apart(card(encrypted=True))['parts'][0], self.PARTS[0])
        with self.assertRaisesRegex(OSError, 'is encrypted, and RecompArch can.t read'):
            unpack.take_apart(card(encrypted=True, change=True))

    def test_refused(self):
        for data, says in ((b'something else' * 60, 'isn.t a Nintendo 3DS game file'), (struct.pack('<III', 0x2020, 0, 0xA00) + bytes(0x300), 'installable package'),
                           (homebrew()[:-4], 'ends too early'), (homebrew()[:0x40], 'ends too early'), (card()[:0x900], 'ends too early'), (b'', 'isn.t')):
            with self.assertRaisesRegex(unpack.Unreadable, says):
                unpack.take_apart(data)

    def moved(self, table, word, data=DATA, zeroed=8):
        """Homebrew whose data has one relocation, in the first table or the second: the word at its start is `word`"""
        head = b'3DSX' + struct.pack('<HHIIIIII', 0x20, 8, 0, 0, len(CODE), len(CONSTANT), len(data) + 8, zeroed)
        counts = [0, 0, 0, 0, 0, 0]
        counts[4 + table] = 1
        return unpack.take_apart(head + struct.pack('<6I', *counts) + CODE + CONSTANT + struct.pack('<I', word) + data[4:] + bytes(max(0, 8 - zeroed)) +
                                 struct.pack('<HH', 0, 1))['parts'][2][2]

    def test_moved(self):
        """Relocations as the program's loader makes them (runtime/n3ds/loader/n3ds_program.cpp): an address, or how far away it is"""
        self.assertEqual(self.moved(0, 0x1004), struct.pack('<I', 0x101004))
        self.assertEqual(self.moved(1, 0x1004), struct.pack('<I', (0x101004 - 0x102000) & 0xFFFFFFFF))
        self.assertEqual(self.moved(1, 1 << 28 | 0x1004), struct.pack('<I', (0x101004 - 0x102000) & 0x7FFFFFFF))
        self.assertEqual(self.moved(0, 0x3000), struct.pack('<I', 0x103000))        # (the program's end is still allowed)
        for table, word, says in ((0, 0x3001, 'points outside'), (1, 0x0FFFFFFF, 'points outside'), (0, 1 << 28 | 4, 'unknown kind'), (1, 2 << 28 | 4, 'unknown kind')):
            with self.assertRaisesRegex(unpack.Unreadable, says):
                self.moved(table, word)
        with self.assertRaisesRegex(unpack.Unreadable, 'header makes no sense'):
            self.moved(0, 0, zeroed=len(DATA) + 9)                                  # (more zeros than the part is long)

    def test_memory_layout(self):
        self.assertEqual(unpack.take_apart(with_files({}))['parts'], unpack.take_apart(card())['parts'])
        for change in ((0, 0, 0x100004), (1, 0, 0x101800), (2, 2, 0x1001), (2, 1, 0x10000000), (2, 0, 0x3FFFF000)):
            with self.subTest(change), self.assertRaisesRegex(unpack.Unreadable, 'memory layout makes no sense'):
                unpack.take_apart(with_files({}, layout=change))

    def test_code_modules(self):
        """The code modules among the game's files, and no others"""
        files = {'picture.bin': b'no code', 'Battle.cro': b'code 1', 'static.CRS': b'what the program offers', 'last.cro': b'', 'film.bin': bytes(0x400)}
        self.assertEqual(unpack.take_apart(with_files(files))['modules'], [(n, files[n]) for n in ('Battle.cro', 'static.CRS', 'last.cro')])
        self.assertEqual(unpack.take_apart(card())['modules'], [])
        with self.assertRaisesRegex(unpack.Unreadable, "files are missing"):
            unpack.take_apart(with_files(files)[:-0x200])

    def test_modules(self):
        """Code modules among the files; a file that names the same bytes again and again is refused, not copied each time"""
        def files(count, size=0x1000):
            name = 'own.cro'.encode('utf-16-le')
            table = (bytes(8) + struct.pack('<QQII', 0, size, 0, len(name)) + name + bytes(-len(name) % 4)) * count
            return struct.pack('<IIIIIIIIII', 0x28, 0, 0, 0, 0, 0, 0, 0x28, len(table), 0x28 + len(table)) + table + b'M' * size
        self.assertEqual(unpack._modules(files(1), 0, len(files(1))), [('own.cro', b'M' * 0x1000)])
        with self.assertRaisesRegex(unpack.Unreadable, 'overlap'):
            unpack._modules(files(100), 0, len(files(100)))

    def test_decompress(self):
        self.assertEqual(unpack.decompress(packed(CODE, b'abc', 12)), CODE + b'abc' * (1 + 6 * 12))
        broken = bytearray(packed(CODE, b'abc', 12))
        broken[-4] += 1                         # (it says that a byte more comes out)
        with self.assertRaises(unpack.Unreadable):
            unpack.decompress(bytes(broken))
        with self.assertRaises(unpack.Unreadable):
            unpack.decompress(bytes(16))


Host = ctypes.c_void_p * 5


class Layout(ctypes.Structure):
    _fields_ = [(n, ctypes.c_uint32) for n in ('state', 'code', 'slot', 'slots_at', 'shift_at', 'tick_at')] + [('find', ctypes.c_void_p)]


class Module(ctypes.Structure):
    _fields_ = [('name', ctypes.c_char_p), ('entries', ctypes.c_void_p), ('count', ctypes.c_size_t), ('size', ctypes.c_uint32), ('number', ctypes.c_int)]


class Library(ctypes.Structure):
    _fields_ = [('abi', ctypes.c_uint32), ('program', ctypes.POINTER(Module)), ('layout', Layout), ('source', ctypes.c_char_p)]


def llvm():
    try:
        folder = build_game_dll.find_llvm(None)
    except SystemExit:
        return None
    linker = build_game_dll.exe('lld-link' if os.name == 'nt' else 'ld.lld')
    return folder if os.path.exists(os.path.join(folder, linker)) else None


def close(library):
    """(Windows doesn't delete a library that is open)"""
    if os.name == 'nt':
        ctypes.windll.kernel32.FreeLibrary(ctypes.c_void_p(library._handle))


@unittest.skipUnless(build_game_dll.own_target() and llvm(), 'needs an x86-64 PC with clang and lld')
class BuildGame(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory(prefix='n3ds-build-')
        self.addCleanup(self.dir.cleanup)
        self.steps = []

    def build(self, name, rom, stamp='a stamp'):
        """As the hub does it -> the library's path"""
        out = os.path.join(self.dir.name, name)
        job = types.SimpleNamespace(rom=rom, out=out, work=os.path.join(self.dir.name, 'work'), missed=None, llvm=llvm(), target=build_game_dll.own_target(), jobs=2,
                                    stamp=stamp, progress=lambda *step: self.steps.append(step))
        before = len(self.steps)
        self.assertIsNone(core_n3ds.CORE['build'](job))
        steps = self.steps[before:]
        # what the hub shows: step 1 (reading) and then 2 (compiling), how much of how much, and a text
        self.assertEqual({step[0] for step in steps}, {1, 2})
        self.assertEqual([step[0] for step in steps], sorted(step[0] for step in steps))
        for _, done, total, text in steps:
            self.assertLessEqual(done, total)
            self.assertTrue(text)
        return out

    def compiled(self):
        """How many files the last build compiled"""
        return sum(step[3] == 'Compiling' for step in self.steps)

    def test_library(self):
        library = ctypes.CDLL(self.build('one.dll', homebrew()))        # (needs no other library: it has no imports at all)
        self.addCleanup(close, library)
        self.assertGreaterEqual(self.compiled(), 4)                     # (the code, the list of functions, source.cpp, glue.cpp, arm_vfp.cpp)
        self.assertEqual(ctypes.string_at(ctypes.addressof(ctypes.c_char.in_dll(library, 'recomp_rom_stamp'))), b'a stamp')
        get = library.recomp_n3ds_game
        get.restype, get.argtypes = ctypes.POINTER(Library), [ctypes.c_uint32, ctypes.c_void_p]
        host = Host()
        self.assertFalse(get(2, ctypes.addressof(host)))                # (another version)
        self.assertFalse(get(1, None))
        got = get(1, ctypes.addressof(host)).contents
        self.assertEqual(got.abi, 1)
        self.assertEqual(got.source.decode(), hashlib.sha256(MOVED + CONSTANT + DATA).hexdigest())
        self.assertEqual(got.program.contents.name, b'n3ds_main')
        self.assertGreaterEqual(got.program.contents.count, 1)
        self.assertEqual((got.layout.slot, got.layout.slots_at), (16, 0))       # (two addresses and a function; the list comes first)

    def test_a_file_of_gigabytes(self):
        """From a path, as the hub gives it: only what is needed is read"""
        path = os.path.join(self.dir.name, 'rom.bin')
        with open(path, 'wb') as f:
            make_sparse(f)
            f.write(homebrew())
            f.seek((3 << 30) - 1)    # (mostly a hole. Not truncate: on Windows that writes every zero)
            f.write(bytes(1))
        # (a disk that knows no holes, as exFAT, takes the room; there is nothing to check then)
        if room(path) < 3 << 30:
            self.assertLess(room(path), 16 << 20)
        tracemalloc.start()
        try:
            self.build('large.dll', path)
            self.assertLess(tracemalloc.get_traced_memory()[1], 200 << 20)
        finally:
            tracemalloc.stop()
        with open(path, 'wb'):
            pass
        with build_n3ds_game.unpack.opened(path) as data:
            self.assertRaises(build_n3ds_game.unpack.Unreadable, build_n3ds_game.unpack.take_apart, data)

    @unittest.skipIf(os.name == 'nt', 'the Windows linker writes the unwind tables by itself')
    def test_unwind_table(self):
        """An instruction nobody compiled is left with an exception through this code: without the table the program ends there"""
        with open(self.build('one.so', homebrew()), 'rb') as f:
            data = f.read()
        at, size, count = struct.unpack_from('<Q', data, 0x20)[0], *struct.unpack_from('<HH', data, 0x36)
        kinds = [struct.unpack_from('<I', data, at + k * size)[0] for k in range(count)]
        self.assertIn(0x6474E550, kinds)                                # (PT_GNU_EH_FRAME)

    def test_rounding_is_left_to_the_console(self):
        """A 3DS thread rounds towards zero. A number the compiler works out by itself is rounded to the nearest"""
        source = os.path.join(self.dir.name, 'third.cpp')
        out = os.path.join(self.dir.name, 'third.dll')
        with open(source, 'w', encoding='ascii') as f:
            f.write('#ifdef _WIN32\n#define EXPORT extern "C" __declspec(dllexport)\nextern "C" int _fltused = 0;\n#else\n'
                    '#define EXPORT extern "C" __attribute__((visibility("default")))\n#endif\n'
                    'EXPORT __attribute__((noinline)) float third() { return 1.0f / 3.0f; }\n'
                    'EXPORT unsigned rounded(unsigned how)\n{\n    const unsigned old = __builtin_ia32_stmxcsr();\n    __builtin_ia32_ldmxcsr((old & ~0x6000u) | how << 13);\n'
                    '    volatile float value = third();\n    __builtin_ia32_ldmxcsr(old);\n    return *(volatile unsigned*)&value;\n}\n')
        objs, target = os.path.join(self.dir.name, 'objs'), build_game_dll.own_target()
        clang_cmd, clang = build_game_dll.tool(llvm(), 'clang++')
        if not os.path.exists(clang):
            clang_cmd, clang = build_game_dll.tool(llvm(), 'clang')
        objects = build_n3ds_game.compile_all([source], objs, build_n3ds_game.FLAGS + build_game_dll.TARGET[target], clang_cmd, clang, 1, lambda text: None)
        build_n3ds_game.link(objects, objs, out, target, llvm())
        library = ctypes.CDLL(out)
        self.addCleanup(close, library)
        self.assertEqual([library.rounded(0) & 0xFFFFFFFF, library.rounded(3) & 0xFFFFFFFF], [0x3EAAAAAB, 0x3EAAAAAA])

    def test_only_what_changed(self):
        self.build('one.dll', homebrew())
        self.steps.clear()
        self.build('two.dll', homebrew())
        self.assertEqual(self.compiled(), 0)
        self.build('three.dll', homebrew(CODE.replace(struct.pack('<I', 0xE3A01005), struct.pack('<I', 0xE3A01006))))       # (r1 = 6)
        self.assertTrue(1 <= self.compiled() < 5, self.compiled())

    def test_says_why_not(self):
        job = types.SimpleNamespace(rom=b'no program', out=os.path.join(self.dir.name, 'x.dll'), work=self.dir.name, missed=None, llvm=llvm(), jobs=1, stamp='',
                                    progress=lambda *step: None)
        self.assertEqual(core_n3ds.CORE['build'](job), "This isn't a Nintendo 3DS game file.")

    def asked(self, rom, missed=None):
        """What the recompiler is asked for, without building: (the program's description, the places missed before)"""
        class Enough(build_n3ds_game.BuildError):
            pass
        job = types.SimpleNamespace(rom=rom, out=os.path.join(self.dir.name, 'x.dll'), work=os.path.join(self.dir.name, 'work'), missed=missed, llvm=llvm(), jobs=1,
                                    stamp='', progress=lambda *step: None)
        with mock.patch.object(build_n3ds_game.recompile, 'recompile_main', side_effect=Enough('enough')) as main, \
             mock.patch.object(build_n3ds_game.recompile.modules, 'read', side_effect=lambda data, main_program: (data, main_program)):
            self.assertEqual(core_n3ds.CORE['build'](job), 'enough')
        return main.call_args.args[3:]

    def test_what_the_game_and_earlier_plays_say(self):
        """The game's own list of its functions (.crs), and the places an earlier play went to that nobody had found"""
        self.assertEqual(self.asked(homebrew()), (None, ()))
        rom = with_files({'a.cro': b'a module', 'static.crs': b'the list'})
        self.assertEqual(self.asked(rom)[0], (b'the list', True))
        missed = os.path.join(self.dir.name, 'missed.txt')
        with open(missed, 'w', encoding='ascii') as f:
            f.write('100010\n100021\n')
        self.assertEqual(sorted(self.asked(rom, missed)[1]), sorted(build_n3ds_game.recompile.read_missed(missed)[0]))
        self.assertEqual(len(self.asked(rom, missed)[1]), 2)

    def test_names_its_files(self):
        top = os.path.join(HERE, '..', '..')
        for name in core_n3ds.CORE['files']:
            self.assertTrue(os.path.isfile(os.path.join(top, name)), name)


if __name__ == '__main__':
    unittest.main()
