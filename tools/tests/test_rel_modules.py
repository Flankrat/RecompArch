# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/rel_modules.py on the made-up .rel of test_rel_link.py (no game data): the
stand-in link, which instructions read their value from memory, and that the checked hash is
the same wherever the game links the module.

  python -m unittest discover -s tools/tests -v
"""
import json
import os
import random
import struct
import sys
import unittest
import unittest.mock

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
os.environ.setdefault('RECOMP_GAME', 'melee')   # game_config needs a game to import
import rel_link  # noqa: E402
import rel_modules  # noqa: E402
from test_rel_link import make_rel  # noqa: E402

TEXT = rel_modules.CANON_BASE + 0x100   # the made-up module's code at the stand-in address


class RelModulesTest(unittest.TestCase):
    def setUp(self):
        self.m, self.dyn, self.masked, self.problems = rel_modules.link_canonical(make_rel())
        self.begin, _, self.img = self.m.code_range()

    def word(self, off):
        return struct.unpack_from('>I', self.img, off)[0]

    def test_stand_in_address(self):
        self.assertEqual(self.begin, TEXT)

    def test_main_dol_values_are_fixed(self):
        # main.dol never moves: its relocations get their real values; an absolute one stays
        # in the hash, a branch (relative: its word depends on where the module is) doesn't,
        # but its target is known, so it isn't read from memory either
        self.assertEqual(self.word(8), 0x48000001 | ((0x80001000 - (TEXT + 8)) & 0x03FFFFFC))
        self.assertEqual(self.word(0x0C), 0x80002000)
        self.assertIn(TEXT + 8, self.masked)
        self.assertNotIn(TEXT + 8, self.dyn)
        self.assertNotIn(TEXT + 0x0C, self.masked)

    def test_own_address_halves_read_from_memory(self):
        self.assertEqual(self.dyn.get(TEXT), 'imm')       # lis  (HA of its .bss)
        self.assertEqual(self.dyn.get(TEXT + 4), 'imm')   # addi (LO)
        self.assertIn(TEXT, self.masked)

    def test_own_branch_is_the_same_anywhere(self):
        # a branch within the module is relative: nothing to fill in
        self.assertNotIn(TEXT + 0x10, self.dyn)
        self.assertNotIn(TEXT + 0x10, self.masked)

    def test_word_in_code_is_reported(self):
        # a 32-bit address in the code itself (+0x14) can't be read as an instruction value
        self.assertIn(TEXT + 0x14, self.masked)
        self.assertTrue(self.problems)

    def test_hash_is_the_same_at_any_address(self):
        want = rel_modules.masked_hash(self.img, self.begin, self.masked)
        for base, bss in ((0x80800000, 0x80900000), (0x8123A940, 0x81300000), (0x90012300, 0x90100000)):
            linked = rel_link.link(make_rel(), base, bss)
            begin, _, img = linked.code_range()
            moved = [a - self.begin + begin for a in self.masked]
            self.assertEqual(rel_modules.masked_hash(img, begin, moved), want, f'at {base:08x}')

    def test_branches_out_that_no_relocation_fills_in(self):
        begin = 0x81000100
        for seed in range(20):
            rng = random.Random(seed)
            words = [rng.choice((0x48000000, 0x48000000, 0x40820000, 0x4C000000)) | rng.randrange(1 << 26) & rng.choice((~0, 0x7F)) & ~2
                     | 2 * (rng.random() < .2) for _ in range(40)]
            m = rel_link.LinkedModule(5, [(1, begin, 160, True, bytearray(struct.pack('>40I', *words))), (2, begin + 160, 64, False, None)])
            masked, want = {begin + 4 * k for k in range(0, 40, 7)}, {}
            for k, w in enumerate(words):
                at = begin + 4 * k
                distance = (w & 0x01FFFFFC) - (w & 0x02000000)
                if w >> 26 == 18 and not w & 2 and at not in masked and not begin <= (at + distance) % (1 << 32) < begin + 160:
                    want[at] = 'rel24'
            got = {}
            rel_modules.unrelocated_branches(m, masked, got)
            self.assertEqual(got, want)
            self.assertTrue(want)

    def test_branch_into_another_module(self):
        rel = bytearray(make_rel())
        struct.pack_into('>I', rel, 0x58, 7)   # the first import list now targets module 7
        m, dyn, masked, _ = rel_modules.link_canonical(bytes(rel))
        begin, _, img = m.code_range()
        self.assertEqual(dyn.get(begin + 0x10), 'rel24')   # bl into module 7: target from memory
        self.assertEqual(dyn.get(begin), 'imm')
        # the stand-in target is main.dol's start, so the analysis finds no function there
        w = struct.unpack_from('>I', img, 0x10)[0]
        li = ((w & 0x03FFFFFC) ^ 0x02000000) - 0x02000000
        self.assertEqual((begin + 0x10 + li) & 0xFFFFFFFF, rel_modules.PLACEHOLDER_CALL)


    def test_names_are_one_folder(self):
        self.assertEqual(rel_modules.cname('rel/a.rel'), 'a')
        self.assertEqual(rel_modules.cname('x/common2.pac:18'), 'common2_18')
        self.assertEqual(rel_modules.cname('a.arc:dir/m.rel'), 'm')
        # a disc archive's own names can hold anything: a drive, "..", a stream name
        for p in ('a.arc:c:m.rel', 'a.arc:..', 'a.arc:b/...rel', 'a.arc:b\\c.rel', 'a.arc:x|y.rel'):
            for name in (rel_modules.cname(p), rel_modules.long_name(p)):
                self.assertNotRegex(name, r'[<>:"/\\|?*]', p)
                self.assertTrue(name.strip('. '), p)

    def test_compressed_module_files(self):
        # Animal Crossing's foresta.rel.szs (Yaz0) and New Super Mario Bros. Wii's .rel.LZ are
        # modules too, named without their compression suffix
        for n in ('foresta.rel.szs', 'd_a_obj.rel.LZ', 'sora.rel'):
            self.assertTrue(rel_modules.is_rel_name(n), n)
        self.assertFalse(rel_modules.is_rel_name('foresta.szs'))
        self.assertEqual(rel_modules.cname('files/foresta.rel.szs'), 'foresta')
        self.assertEqual(rel_modules.long_name('files/foresta.rel.szs'), 'files_foresta')
        self.assertEqual(rel_modules.cname('rels/d_a_obj.rel.LZ'), 'd_a_obj')

    def test_yaz0_module_is_read_decompressed(self):
        # a Yaz0 file of only literal bytes (each group: a header byte 0xFF, then 8 bytes)
        import tempfile
        raw = make_rel()
        raw += b'\0' * (-len(raw) % 8)
        body = b''.join(b'\xff' + raw[i:i + 8] for i in range(0, len(raw), 8))
        yaz = b'Yaz0' + struct.pack('>I', len(raw)) + b'\0' * 8 + body
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, 'foresta.rel.szs'), 'wb') as f:
                f.write(yaz)
            self.assertEqual(rel_modules.read_file(d, 'foresta.rel.szs'), raw)


    def test_a_module_is_told_by_its_header_whatever_the_file_is_called(self):
        import tempfile
        raw = make_rel()
        other = bytearray(raw)
        other[-1] ^= 0xFF
        other = bytes(other)
        # LZ10 of only literal bytes (each group: a flag byte 0, then 8 bytes)
        packed = b'\x10' + len(other).to_bytes(3, 'little') + b''.join(b'\0' + other[i:i + 8] for i in range(0, len(other), 8))
        linked = bytearray(raw)
        struct.pack_into('>I', linked, 4, 0x80001000)      # "next": a module in use, not a file's
        files = {'rel/main.bin': packed, 'module_copy.dat': raw, 'relS.rel': raw, 'rel/texture.bin': b'\x10\0\x02\0' + b'\1' * 600,
                 'rel/zero.bin': bytes(4096), 'rel/short.bin': raw[:0x60], 'rel/dump.bin': bytes(linked),
                 'barrel.dat': raw}        # ("rel" only inside a word: not looked at)
        with tempfile.TemporaryDirectory() as d:
            for name, data in files.items():
                os.makedirs(os.path.dirname(os.path.join(d, 'files', name)), exist_ok=True)
                with open(os.path.join(d, 'files', name), 'wb') as f:
                    f.write(data)
            cache = os.path.join(d, 'out', 'unnamed_modules.json')
            root = os.path.join(d, 'files')
            for _ in range(2):   # found, then remembered
                self.assertEqual(rel_modules.unnamed_modules(root, ['relS.rel'], cache), ['rel/main.bin'])
            self.assertEqual(rel_modules.unnamed_modules(root, [], cache), ['module_copy.dat', 'rel/main.bin'])
            self.assertEqual(rel_modules.read_file(root, 'rel/main.bin'), other)
            self.assertEqual(rel_modules.read_file(root, 'module_copy.dat'), raw)
            self.assertEqual(rel_modules.read_file(root, 'rel/texture.bin'), files['rel/texture.bin'])
            os.remove(os.path.join(root, 'module_copy.dat'))      # the install changed: looked at again
            self.assertEqual(rel_modules.unnamed_modules(root, [], cache), ['rel/main.bin'])

    def test_a_kept_answer_that_cannot_be_used_is_made_again(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            root, out = os.path.join(d, 'install'), os.path.join(d, 'out')
            cache = os.path.join(out, 'unnamed_modules.json')
            os.makedirs(os.path.join(root, 'rel'))
            with open(os.path.join(root, 'rel', 'main.bin'), 'wb') as f:
                f.write(make_rel())
            self.assertEqual(rel_modules.unnamed_modules(root, [], cache), ['rel/main.bin'])
            with open(cache, 'rb') as f:
                whole = f.read()
            key = json.loads(whole)['key']
            damaged = [whole[:n] for n in range(len(whole))] + [b'\xff\xfe\0', b'[]', b'null', b'[' * 100000,
                       json.dumps({'key': key}).encode(), json.dumps({'key': key, 'found': [1]}).encode(),
                       json.dumps({'key': key, 'found': 'rel/main.bin'}).encode()]
            for data in damaged:
                with open(cache, 'wb') as f:
                    f.write(data)
                self.assertEqual(rel_modules.unnamed_modules(root, [], cache), ['rel/main.bin'], data[:80])
                with open(cache, 'rb') as f:
                    self.assertEqual(f.read(), whole)
            self.assertEqual(os.listdir(out), ['unnamed_modules.json'])   # (no half-written one left)

            def stopped(*_):
                raise KeyboardInterrupt
            with open(os.path.join(root, 'rel', 'new.bin'), 'wb') as f:
                f.write(b'x')
            with unittest.mock.patch.object(json, 'dump', stopped), self.assertRaises(KeyboardInterrupt):
                rel_modules.unnamed_modules(root, [], cache)
            with open(cache, 'rb') as f:
                self.assertEqual(f.read(), whole)      # a stopped build leaves the old one as it was

    def test_modules_in_a_cri_archive(self):
        import tempfile
        raw = make_rel()
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, 'image.cvm'), 'wb') as f:
                f.write(make_cvm({'_MAIN.REL': raw, 'TEXTURE.BIN': bytes(3000)}))
            self.assertEqual(rel_modules.unnamed_modules(d, []), ['image.cvm:_MAIN.REL'])
            self.assertEqual(rel_modules.read_file(d, 'image.cvm:_MAIN.REL'), raw)
            self.assertEqual(rel_modules.module_names(['image.cvm:_MAIN.REL']), ['_MAIN'])

    def test_damaged_files_are_passed_over(self):
        import tempfile
        raw = make_rel()
        packed = b'\x10' + len(raw).to_bytes(3, 'little') + b''.join(b'\0' + raw[i:i + 8] for i in range(0, len(raw), 8))
        files = {'rel/good.bin': raw,
                 'rel/cut.bin': packed[:len(packed) - 40],              # starts like a module, ends too early
                 'a.cvm': make_cvm({'A.REL': raw}, folder_at=17),      # its folder is the root again
                 'b.cvm': make_cvm({'B.REL': raw}, root_size=0xFFFFFFF0),
                 'c.cvm': make_cvm({'C.REL': raw})[:17 * 2048 + 40],    # cut off inside the root's list
                 'd.cvm': b'CVMH' + bytes(5000)}
        with tempfile.TemporaryDirectory() as d:
            for name, data in files.items():
                os.makedirs(os.path.dirname(os.path.join(d, name)), exist_ok=True)
                with open(os.path.join(d, name), 'wb') as f:
                    f.write(data)
            for have in ([], ['rel/cut.bin']):
                self.assertEqual(rel_modules.unnamed_modules(d, have), ['a.cvm:A.REL', 'rel/good.bin'])
            path, what, functions = rel_modules.build(('GZZE01', d, 'rel/cut.bin', os.path.join(d, 'out'), None, None, None, None))
            self.assertEqual((path, functions), ('rel/cut.bin', -1))
            self.assertIn('not read', what)

    def test_modules_in_a_disc_u8_archive(self):
        # Skyward Sword keeps its actors' modules in files/rels.arc, a U8 archive: they are
        # found there and read back, named after the file; one that is also loose is left out
        import tempfile
        raw = make_rel()
        other = bytearray(raw)
        other[-1] ^= 0xFF   # (a different module)
        arc = make_u8({'rels/d_a_testNP.rel': bytes(other), 'rels/d_a_sameNP.rel': raw, 'readme.txt': b'x'})
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, 'files', 'rels'))
            with open(os.path.join(d, 'files', 'rels.arc'), 'wb') as f:
                f.write(arc)
            with open(os.path.join(d, 'files', 'rels', 'd_a_sameNP.rel'), 'wb') as f:
                f.write(raw)
            with open(os.path.join(d, 'files', 'stage.arc'), 'wb') as f:
                f.write(arc)   # (not an archive of modules by its name: not read)
            got = rel_modules.disc_archive_files(d, ['files/rels/d_a_sameNP.rel'])
            self.assertEqual(got, ['files/rels.arc:rels/d_a_testNP.rel'])
            self.assertEqual(rel_modules.read_file(d, got[0]), bytes(other))
            self.assertEqual(rel_modules.cname(got[0]), 'd_a_testNP')
            self.assertEqual(rel_modules.long_name(got[0]), 'files_rels_rels_d_a_testNP')


class RsoModulesTest(unittest.TestCase):
    """A .rso (test_rso_link.py's made-up one: a .long against its .bss, bl foo, lis/addi
    foo) linked at the stand-in address (link_canonical_rso)."""

    def setUp(self):
        from test_rso_link import make_rso
        rso = bytearray(make_rso())
        struct.pack_into('>I', rso, 0x18, 1)   # version 1, as in the real files
        self.rso = bytes(rso)
        self.m, self.dyn, self.masked, self.problems = rel_modules.link_canonical_rso(self.rso)
        self.begin, _, self.img = self.m.code_range()

    def test_recognised(self):
        self.assertTrue(rel_modules.is_rso(self.rso))
        self.assertFalse(rel_modules.is_rso(make_rel()))
        self.assertEqual(self.m.id, rel_modules.RSO_MODULE_ID)
        self.assertEqual(self.begin, rel_modules.CANON_BASE + 0x80)   # the prolog's section

    def test_imports_read_from_memory(self):
        # whatever the game's linker makes of them (the static module's, another .rso's, or
        # the module's own "unresolved" function): read from the code in memory
        self.assertEqual(self.dyn.get(self.begin + 4), 'rel24')
        self.assertEqual(self.dyn.get(self.begin + 8), 'imm')
        self.assertEqual(self.dyn.get(self.begin + 12), 'imm')
        self.assertEqual(self.m.imports, ['foo'])

    def test_pointer_in_code_masked(self):
        # a .long against the .bss in the code: masked (the code reads it from memory), no problem
        self.assertIn(self.begin, self.masked)
        self.assertNotIn(self.begin, self.dyn)
        self.assertEqual(self.problems, [])

    def test_hash_is_the_same_at_any_address(self):
        import rso_link
        want = rel_modules.masked_hash(self.img, self.begin, self.masked)
        exports = {'foo': (0x80345678, 1)}
        for base, bss, stubs in ((0x80A185C0, 0x80A20240, 0x80001000), (0x9015EFE0, 0x90232880, 0x90230000)):
            begin, _, img = rso_link.link(self.rso, base, bss, exports, stubs).code_range()
            moved = [a - self.begin + begin for a in self.masked]
            self.assertEqual(rel_modules.masked_hash(img, begin, moved), want, f'at {base:08x}')

    def test_static_module_functions(self):
        # with the .sel's exports the analysis sees the real callee, and main.dol gets it as a
        # function start (relmods/dol_calls.json)
        m, dyn, _, _ = rel_modules.link_canonical_rso(self.rso, {'foo': 0x80345678})
        begin, _, img = m.code_range()
        w = struct.unpack_from('>I', img, 4)[0]
        li = ((w & 0x03FFFFFC) ^ 0x02000000) - 0x02000000
        self.assertEqual((begin + 4 + li) & 0xFFFFFFFF, 0x80345678)
        self.assertEqual(m.dol_calls, [0x80345678])
        self.assertEqual(dyn.get(begin + 4), 'rel24')   # (still read from memory when it runs)

    def test_sel_matches_its_program(self):
        # a .sel names .text by its ELF section number (2); the DOL text section where its
        # exports start functions is found
        dol = bytearray(0x100 + 0x40)
        struct.pack_into('>I', dol, 4, 0x100)           # text1 at file offset 0x100
        struct.pack_into('>I', dol, 0x48 + 4, 0x80006000)
        struct.pack_into('>I', dol, 0x90 + 4, 0x40)
        for o in (0x00, 0x10, 0x20):
            struct.pack_into('>I', dol, 0x100 + o, 0x9421FFF0)   # stwu r1, -16(r1)
        sel = bytearray(0x200)
        struct.pack_into('>7I', sel, 0, 0, 0, 1, 0x58, 0, 0, 1)
        struct.pack_into('>III', sel, 0x40, 0x100, 48, 0x180)
        for k, (n, v) in enumerate((('a', 0x00), ('b', 0x10), ('c', 0x20))):
            struct.pack_into('>IIII', sel, 0x100 + 16 * k, 2 * k, v, 2, 0)
            sel[0x180 + 2 * k:0x182 + 2 * k] = n.encode() + b'\0'
        got = rel_modules.sel_text_exports(bytes(sel), bytes(dol))
        self.assertEqual(got, {'a': 0x80006000, 'b': 0x80006010, 'c': 0x80006020})
        # another program (no function starts there): not its static module
        other = bytearray(dol)
        for o in (0x00, 0x10, 0x20):
            struct.pack_into('>I', other, 0x100 + o, 0x38600000)
            struct.pack_into('>I', other, 0x100 + o - 4 if o else 0x13C, 0x38600000)
        self.assertIsNone(rel_modules.sel_text_exports(bytes(sel), bytes(other)))


def make_cvm(files, folder_at=None, root_size=None):
    """A CRI .cvm archive's ISO9660 volume (made up): the files in its root, and with folder_at a
    folder FOLDER whose list is that sector."""
    sector = 2048

    def record(name, lba, size, flags):
        name = name.encode()
        rec = bytearray(33) + name + (b'' if len(name) % 2 else b'\0')
        rec[0], rec[25], rec[32] = len(rec), flags, len(name)
        struct.pack_into('<I', rec, 2, lba)
        struct.pack_into('<I', rec, 10, size)
        return bytes(rec)
    listing, body, lba = record('\0', 17, sector, 2) + record('\1', 17, sector, 2), b'', 18
    for name, data in files.items():
        listing += record(name + ';1', lba, len(data), 0)
        body += data + bytes(-len(data) % sector)
        lba += -(-len(data) // sector)
    if folder_at is not None:
        listing += record('FOLDER', folder_at, sector, 2)
    pvd = bytearray(sector)
    pvd[:6] = b'\x01CD001'
    pvd[156:156 + 34] = record('\0', 17, sector if root_size is None else root_size, 2)
    return bytes(16 * sector) + bytes(pvd) + listing + bytes(-len(listing) % sector) + body


def make_u8(files):
    """A U8 archive of {path: bytes} (one level of folders)."""
    folders = sorted({p.rsplit('/', 1)[0] for p in files if '/' in p})
    nodes, names, blobs = [], bytearray(b'\0'), []

    def name(n):
        off = len(names)
        names.extend(n.encode() + b'\0')
        return off
    entries = [('d', '', None)]
    for p in sorted(p for p in files if '/' not in p):
        entries.append(('f', p, files[p]))
    for fo in folders:
        kids = sorted(p for p in files if p.startswith(fo + '/'))
        entries.append(('d', fo, len(entries) + 1 + len(kids)))
        entries += [('f', k.split('/', 1)[1], files[k]) for k in kids]
    count = len(entries)
    root = 0x20
    data_start = (root + 12 * count + 1024 + 31) & ~31
    out_data = bytearray()
    for kind, n, v in entries:
        if kind == 'd':
            nodes.append((0x01000000 | (name(n) if n else 0), 0, count if not n else v))
        else:
            off = data_start + len(out_data)
            out_data.extend(v + b'\0' * (-len(v) % 32))
            nodes.append((name(n), off, len(v)))
    head = b'\x55\xAA\x38\x2D' + struct.pack('>III', root, 12 * count + len(names), data_start) + b'\0' * 16
    table = b''.join(struct.pack('>III', *n) for n in nodes) + bytes(names)
    return head + table + b'\0' * (data_start - len(head) - len(table)) + bytes(out_data)


if __name__ == '__main__':
    unittest.main()
