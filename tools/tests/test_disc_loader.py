# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests for tools/disc_loader.py: the disc's apploader (its body at 0x81200000 and its trailer DOL)
read from a made-up apploader.img shaped like Call of Duty 2's and Metroid Prime Trilogy's, the
stub its functions jump to (copied below the trailer), the functions found in it, and the names
of the pieces the build compiles (what runtime/cpu/hot_code.cpp FindDiscPiece reads).

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import json
import os
import shutil
import struct
import sys
import tempfile
import types
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import disc_loader   # noqa: E402

BLR, NOP = 0x4E800020, 0x60000000
MFLR_R0, MTLR_R0 = 0x7C0802A6, 0x7C0803A6
BODY = 0x81200000
TRAILER = 0x81300000


def dform(op, d, a, imm):
    return (op << 26) | (d << 21) | (a << 16) | (imm & 0xFFFF)


def bl(at, to):
    return 0x48000001 | ((to - at) & 0x03FFFFFC)


def words(ws):
    return b''.join(struct.pack('>I', w) for w in ws)


def body_code():
    """The body: a hidden function at +0x10 (only its address is made, lis/addi, as the
    apploader's entry hands out init/main/close), the entry at +0x20 calling a helper at +0x40."""
    w = [NOP] * 0x18
    w[0x00 // 4] = BLR                       # (the end of something before it)
    w[0x10 // 4:0x18 // 4] = [0x38600001, BLR]   # hidden: li r3,1; blr
    w[0x20 // 4:0x38 // 4] = [MFLR_R0, dform(37, 1, 1, -8), dform(36, 0, 1, 12),
                              dform(15, 5, 0, 0x8120), dform(14, 5, 5, 0x10),   # lis r5,0x8120; addi r5,r5,0x10
                              bl(BODY + 0x34, BODY + 0x40)]
    w[0x38 // 4:0x40 // 4] = [MTLR_R0, BLR]
    w[0x40 // 4:0x48 // 4] = [0x38600002, BLR]   # helper: li r3,2; blr
    w += [NOP] * 0x40   # (room: 256 bytes past the last function)
    return words(w)


def trailer_dol():
    """The trailer: a DOL whose text runs at 81300000 (entry, calling a function at +0x100) and
    one data section with a pointer to a function at +0x200, and a .bss."""
    text = [NOP] * 0x100
    text[0] = bl(TRAILER, TRAILER + 0x100)
    text[1] = BLR
    text[0x100 // 4:0x108 // 4] = [0x38600003, BLR]
    text[0x1FC // 4] = BLR
    text[0x200 // 4:0x208 // 4] = [0x38600004, BLR]
    text = words(text)
    data = struct.pack('>I', TRAILER + 0x200) + bytes(0x1C)
    offs = [0] * 18
    addrs = [0] * 18
    sizes = [0] * 18
    offs[0], addrs[0], sizes[0] = 0x100, TRAILER, len(text)
    offs[7], addrs[7], sizes[7] = 0x100 + len(text), TRAILER + 0x1000, len(data)
    head = struct.pack('>18I', *offs) + struct.pack('>18I', *addrs) + struct.pack('>18I', *sizes)
    head += struct.pack('>3I', TRAILER + 0x2000, 0x100, TRAILER)
    head += bytes(0x100 - len(head))
    return head + text + data


STUB = TRAILER - 0x80   # where the entry copies the stub (Call of Duty 2: 812FFF80)
STUB_CODE = [dform(15, 4, 0, 0x8120), NOP,            # (the cache flush, shortened)
             dform(32, 0, 1, 12), MTLR_R0, dform(14, 1, 1, 8), BLR]   # lwz r0,12(r1); mtlr r0; addi r1,r1,8; blr


def stub_body_code():
    """A body shaped like Call of Duty 2's: the stub's bytes at +4 (after a blr), and an entry at
    +0x20 that makes the stub's start and end addresses (for its copy) and then jumps to where it
    is copied with lis/addi/mtlr r5/blr, as the apploader's init/main/close do."""
    w = [NOP] * 0x40
    w[0] = BLR
    w[1:1 + len(STUB_CODE)] = STUB_CODE   # 81200004-8120001C
    entry = [dform(15, 3, 0, 0x8120), dform(14, 29, 3, 4),      # r29 = 81200004
             dform(15, 3, 0, 0x8120), dform(14, 0, 3, 0x1C),    # r0 = 8120001C
             MFLR_R0, dform(37, 1, 1, -8), dform(36, 0, 1, 12),
             dform(15, 5, 0, 0x8130), dform(14, 5, 5, -0x80),   # r5 = 812FFF80
             0x7CA803A6, BLR]                                    # mtlr r5; blr
    w[0x20 // 4:0x20 // 4 + len(entry)] = entry
    return words(w)


def apploader(trailer=True, body=None):
    body = body or body_code()
    t = trailer_dol() if trailer else b''
    hdr = b'2004/11/10'.ljust(16, b'\0') + struct.pack('>3I', BODY + 0x20, len(body), len(t)) + bytes(4)
    return hdr + body + t


class LoaderTest(unittest.TestCase):
    def test_sections(self):
        ld = disc_loader.Loader(apploader())
        self.assertTrue(ld.has_trailer)
        self.assertEqual([(s.kind, s.addr) for s in ld.sections],
                         [('text', BODY), ('text', TRAILER), ('data', TRAILER + 0x1000)])
        self.assertEqual(ld.entries, [BODY + 0x20, TRAILER])
        self.assertEqual(ld.bss, (TRAILER + 0x2000, 0x100))

    def test_no_trailer(self):
        # an older apploader: the body alone
        ld = disc_loader.Loader(apploader(trailer=False))
        self.assertFalse(ld.has_trailer)
        self.assertEqual(ld.entries, [BODY + 0x20])

    def test_not_an_apploader(self):
        with self.assertRaises(ValueError):
            disc_loader.Loader(bytes(0x40))

    def test_picture(self):
        # the body and the trailer's sections where they run, the rest (and .bss) zero
        ld = disc_loader.Loader(apploader())
        base, pic = ld.ram_picture()
        self.assertEqual(base, BODY)
        self.assertEqual(len(pic), TRAILER + 0x2100 - BODY)
        self.assertEqual(pic[0x20:0x24], struct.pack('>I', MFLR_R0))
        self.assertEqual(pic[TRAILER - BODY + 0x100:TRAILER - BODY + 0x104], struct.pack('>I', 0x38600003))
        self.assertEqual(pic[TRAILER + 0x2000 - BODY:], bytes(0x100))

    def test_functions(self):
        # the entries, what they call, the trailer's data pointer and the body's lis/addi address
        ld = disc_loader.Loader(apploader())
        self.assertEqual(ld.code_constants(), {BODY + 0x10})
        found = set(ld.functions())
        for a in (BODY + 0x10, BODY + 0x20, BODY + 0x40, TRAILER, TRAILER + 0x100, TRAILER + 0x200):
            self.assertIn(a, found, f'{a:08X}')

    def test_body_pointers(self):
        # a table in the body pointing at a case of a function (after its plain b): a start;
        # one pointing where no function can start (after a nop) isn't
        w = list(struct.unpack(f'>{len(body_code()) // 4}I', body_code()))
        w[0x48 // 4:0x50 // 4] = [0x48000010, 0x38600005]   # b +0x10; a case: li r3,5
        w[0x50 // 4:0x54 // 4] = [BLR]
        w[0x60 // 4:0x68 // 4] = [BODY + 0x4C, BODY + 0x58]   # the table (0x58: after a nop)
        ld = disc_loader.Loader(apploader(body=words(w)))
        self.assertEqual(ld.body_pointers(), {BODY + 0x4C})
        self.assertIn(BODY + 0x4C, ld.functions())

    def test_key(self):
        # the name the runtime reads (runtime/cpu/hot_code.cpp FindDiscPiece): "disc_L", 16 hex
        # digits, "_", the address in 8 upper-case hex digits (5 + 17 + 1 + 8 characters)
        key = disc_loader.disc_key('0123456789abcdef', 0x81300000)
        self.assertEqual(key, 'disc_L0123456789abcdef_81300000')
        self.assertEqual(len(key), 5 + 17 + 1 + 8)

    def test_no_stub(self):
        # no jump to a place outside the sections: no stub
        self.assertIsNone(disc_loader.Loader(apploader()).stub)

    def test_stub(self):
        # the jump's target, and the body's bytes the code makes the addresses of that end
        # popping the frame: one more text section where the stub runs, and an entry there
        ld = disc_loader.Loader(apploader(body=stub_body_code()))
        self.assertEqual(ld.stub, (STUB, BODY + 4, BODY + 0x1C))
        self.assertTrue(ld.has_trailer)
        self.assertIn(STUB, ld.entries)
        self.assertTrue(ld.is_text(STUB))
        base, pic = ld.ram_picture()
        self.assertEqual(pic[STUB - base:STUB - base + 0x18], words(STUB_CODE))
        self.assertIn(STUB, ld.functions())
        # the piece compiled there records exactly the stub's bytes (what the runtime checks)
        sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
        from analyze import find_functions
        from rso import Image
        from dol import Section
        _, funcs = find_functions(Image(Section('text', 7, 0, base, pic), []), [STUB])
        f = next(f for f in funcs if f.start == STUB)
        self.assertEqual((f.start, f.end), (STUB, STUB + 0x18))

    def test_stub_without_trailer(self):
        # an older apploader (no trailer) that jumps to a stub all the same (Call of Duty 1)
        ld = disc_loader.Loader(apploader(trailer=False, body=stub_body_code()))
        self.assertFalse(ld.has_trailer)
        self.assertEqual(ld.stub, (STUB, BODY + 4, BODY + 0x1C))

    def test_two_ranges_no_stub(self):
        # two ranges that could be the stub: none (a guess could be wrong)
        w = list(struct.unpack('>64I', stub_body_code()))
        w[0x30:0x30 + 7] = [BLR] + STUB_CODE   # 812000C4-812000DC, after a blr
        w[0x3A:0x3E] = [dform(15, 3, 0, 0x8120), dform(14, 29, 3, 0xC4), dform(15, 3, 0, 0x8120), dform(14, 0, 3, 0xDC)]
        self.assertIsNone(disc_loader.Loader(apploader(body=words(w))).stub)


class JobsTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.path = os.path.join(self.dir, 'apploader.img')
        with open(self.path, 'wb') as fp:
            fp.write(apploader())

    def test_jobs(self):
        jobs = disc_loader.jobs_for(self.path, os.path.join(self.dir, 'img'), 'GQCE52')
        by_addr = {j['addr']: j for j in jobs}
        self.assertIn(TRAILER, by_addr)
        j = by_addr[TRAILER]
        self.assertEqual(j['release'], 'GQCE52')
        self.assertEqual(j['image_base'], BODY)
        with open(j['image'], 'rb') as fp:
            pic = fp.read()
        # (named by the picture: every piece of one apploader has the same id)
        pid = disc_loader.picture_id(pic)
        self.assertEqual(j['key'], disc_loader.disc_key(pid, TRAILER))
        self.assertEqual({k['key'].split('_')[1] for k in jobs}, {'L' + pid})
        self.assertTrue(j['image'].endswith(f'apploader_{pid}.img'))
        # the same apploader again: the same picture file
        again = disc_loader.jobs_for(self.path, os.path.join(self.dir, 'img'), 'GQCE52')
        self.assertEqual(again, jobs)

    def test_called(self):
        # a piece's calls through the lookup into the picture become pieces; others don't
        j = disc_loader.jobs_for(self.path, os.path.join(self.dir, 'img'), 'GQCE52')[0]
        cpp = ('hot_call_81300100(ctx, base); hot_call_80003100(ctx, base); '
               'hot_call_81300002(ctx, base); hot_call_81300800(ctx, base);')
        got = disc_loader.called_jobs(j, cpp)
        # (80003100: not the apploader's; 81300002: not a word; 81300800: zero, nothing the disc put there)
        self.assertEqual([k['addr'] for k in got], [TRAILER + 0x100])
        self.assertEqual(got[0]['key'], j['key'].rsplit('_', 1)[0] + '_81300100')


class BuildStepTest(unittest.TestCase):
    """tools/build_game_code.py disc_loader_code: the pieces of the list compiled, then the ones
    they call in the apploader's memory, until none is missing; a piece already there isn't
    compiled again. (disc_loader.py --list and the compiler are stood in for.)"""

    def setUp(self):
        import build_game_code
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        path = os.path.join(self.dir, 'apploader.img')
        with open(path, 'wb') as fp:
            fp.write(apploader())
        self.jobs = [j for j in disc_loader.jobs_for(path, os.path.join(self.dir, 'img'), 'GQCE52')
                     if j['addr'] == TRAILER]
        self.dest = os.path.join(self.dir, 'hot', '0123456789abcdef')
        a = type('A', (), {'work': self.dir, 'game': 'xgqce', 'jobs': 1, 'progress': None})()
        self.b = build_game_code.Build(a, {})
        self.b.hot_folder = lambda: (os.path.join(self.dir, 'hot'), self.dest, '.dll')
        self.compiled = []

        def compile_pieces(todo, what, window=True):
            # each piece "calls" the trailer's function at +0x100 through the lookup
            self.assertFalse(window)
            for key, img, release, module, at, base, piece in todo:
                self.assertEqual(module, key.split('_')[1])
                self.compiled.append(at)
                with open(piece, 'wb'):
                    pass
                with open(piece + '.cpp', 'w') as f:
                    f.write(f'hot_call_{TRAILER + 0x100:08X}(ctx, base);')
            return [t[6] for t in todo]
        self.b.compile_pieces = compile_pieces
        listing = json.dumps(self.jobs)
        real_run = build_game_code.subprocess.run
        build_game_code.subprocess.run = lambda *a, **k: types.SimpleNamespace(returncode=0, stdout=listing, stderr='')
        self.addCleanup(setattr, build_game_code.subprocess, 'run', real_run)

    def test_follows_calls(self):
        self.b.disc_loader_code()
        self.assertEqual(self.compiled, [TRAILER, TRAILER + 0x100])
        # again: everything is there
        self.compiled.clear()
        self.b.disc_loader_code()
        self.assertEqual(self.compiled, [])

    def test_failed_not_again(self):
        # a piece that didn't compile (its log there, no piece) isn't tried again for the same
        # library; what it would have called isn't followed
        os.makedirs(self.dest)
        with open(os.path.join(self.dest, self.jobs[0]['key'] + '.dll.log'), 'w') as f:
            f.write('did not compile')
        self.b.disc_loader_code()
        self.assertEqual(self.compiled, [])


if __name__ == '__main__':
    unittest.main()
