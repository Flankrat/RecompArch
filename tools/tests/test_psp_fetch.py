# SPDX-License-Identifier: GPL-3.0-or-later
"""How PPSSPP's source is fetched for the PSP family (tools/psp/fetch_ppsspp.py): what is never taken
along, and how pieces are taken out of a file. Without a network: on made-up text."""
import os
import re
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'psp'))
import fetch_ppsspp as fetch        # noqa: E402
import ppsspp_cuts as cuts          # noqa: E402

TEXT = 'one\nstatic int f() {\n\tif (x) {\n\t}\n\treturn 1;\n}\ntwo {\n}\n'


class Cutting(unittest.TestCase):
    def test_a_function(self):
        self.assertEqual(fetch.cut(TEXT, 'static int f', '}', ''), 'one\ntwo {\n}\n')
        self.assertEqual(fetch.cut(TEXT, 'static int f', '}', 'static int f() { return 0; }\n'), 'one\nstatic int f() { return 0; }\ntwo {\n}\n')

    def test_a_block_and_a_line(self):
        self.assertEqual(fetch.cut(TEXT, '\tif (x)', '\t}', ''), 'one\nstatic int f() {\n\treturn 1;\n}\ntwo {\n}\n')
        self.assertEqual(fetch.cut(TEXT, '\treturn 1', '\treturn', ''), TEXT.replace('\treturn 1;\n', ''))

    def test_a_changed_source_stops_it(self):
        for text, first, last in ((TEXT, 'three', '}'), (TEXT + 'two\n', 'two', '}'), (TEXT, 'two', 'no such end')):    # not there, there twice, no end
            with self.assertRaises(ValueError):
                fetch.cut(text, first, last, '')


class LeftOut(unittest.TestCase):
    def test_keys_and_decryption(self):
        """Every file PPSSPP has for them, by name (its list of Dec 22 2026)."""
        for name in ('/ext/libkirk/', '/Core/ELF/PrxDecrypter.*', '/Core/HLE/sceAmctrl.*', '/Core/HLE/sceChnnlsv.*', '/Core/HLE/scePauth.*',
                     '/Core/HLE/scePspNpDrm_user.*', '/Core/HLE/sceResmgr.*', '/Core/HLE/PopsBoot.*', '/Core/Util/PkgUnpack.*', '/Core/Util/PSARUnpack.*'):
            self.assertIn(name, fetch.left_out())
            self.assertIn(f'!{name}\n', fetch.sparse())

    def test_modified_consoles(self):
        for name in ('/Core/HLE/SystemCtrl.*', '/Core/HLE/KUBridge.*'):
            self.assertIn(name, fetch.left_out())

    def test_no_fonts_pictures_or_tools(self):
        """Only what is named comes along at all: no assets but one text file, no folder with keys."""
        wanted = [line for line in fetch.sparse().split('\n') if line and not line.startswith('!')]
        self.assertEqual([line for line in wanted if line.startswith('/assets')], ['/assets/compat.ini'])
        self.assertFalse([line for line in wanted if re.search(r'kirk|flash0|Tools|/UI|\.pgf|^/\*', line)])
        self.assertLess(fetch.sparse().index('/Core/\n'), fetch.sparse().index('!/Core/'))       # (the last pattern that fits decides)

    def test_another_set_of_cuts_is_another_folder(self):
        before = fetch.folder('cache')
        kept, cuts.CUTS = cuts.CUTS, cuts.CUTS[:-1]
        try:
            self.assertNotEqual(fetch.folder('cache'), before)
        finally:
            cuts.CUTS = kept

    def test_stand_ins(self):
        """What stands in for a left-out part holds names, no tables of numbers."""
        folder = os.path.join(ROOT, 'families', 'psp', 'absent')
        count = 0
        for where, _, names in os.walk(folder):
            for name in names:
                with open(os.path.join(where, name), encoding='utf-8') as f:
                    text = f.read()
                self.assertIn('RecompArch', text, name)
                self.assertLess(len(re.findall(r'0x[0-9A-Fa-f]+', text)), 9, name)
                count += 1
        self.assertGreater(count, 15)


class Result(unittest.TestCase):
    """The source is looked through after the cuts, whatever the list of cuts says."""
    def look(self, name, text):
        with tempfile.TemporaryDirectory() as root:
            path = os.path.join(root, *name.split('/'))
            os.makedirs(os.path.dirname(path))
            with open(path, 'w', encoding='utf-8') as f:
                f.write('int fine;\n' + text + '\n')
            return fetch.leftovers(root)

    def test_found_anywhere(self):
        for text in ('#include "ext/libkirk/kirk_engine.h"', '\tint n = pspDecryptPRX(in, out, size);', '\tpgd_open(kirk, header, 2, key);', '\tRegister_KUBridge();',
                     '\t{0, 0, "sctrlHENSetStartModuleHandler"},', '\tbootpath = "disc0:/PSP_GAME/SYSDIR/BOOT.BIN";', '\t"disc0:/PSP_GAME/SYSDIR/EBOOT.OLD",',
                     '// uofw says so', '// As vaudio.prx checks it', '\tLoadArkVshCtrl(); // ARK-4'):
            for name in ('Core/HLE/sceNew.cpp', 'Common/Deep/er/x.h', 'GPU/a.cpp'):
                found = self.look(name, text)
                self.assertEqual([(where, line) for where, line, _why in found][:1], [(name, 2)], text)

    def test_only_our_bit_rate(self):
        """PPSSPP's ATRAC bit-rate formula in the shapes we know can't come back: a bit-rate function that works it out,
        a rate from the frame size, a formula going on, arithmetic with 44100 in an ATRAC file, the OMA table elsewhere.
        The made-up lines below are deliberately not PPSSPP's."""
        caught = {   # text -> the line (counted from 1; line 1 is 'int fine;') that must be named
            '\tint Bitrate() const { return 7 * 1000; }': 2,
            '\tint BitRate() const {\n\t\treturn sampleSize * 3;\n\t}': 2,
            '\tint Bitrate() const\n\t{\n\t\treturn bytesPerFrame / 2;\n\t}': 2,                 # (brace on the next line)
            '\tint GetBitrate(int bpf) const {\n\t\treturn bpf * 8 * 1234;\n\t}': 2,            # (with parameters)
            '\tint Bitrate() const override {\n\t\treturn track_.bytesPerFrame * 5;\n\t}': 2,    # (override)
            '\ttrack_.bitrate = bytesPerFrame + 1;': 2,
            '\tbitrate_ *= sampleSize;': 2,
            '\tint bitRate = BytesPerFrame;': 2,
            '\tint rate = bytesPerFrame * 3;': 2,                                              # (a local variable)
            '\ttrack_.bitrate = (codec\n\t\t* 3) / 7;': 2,                                    # (goes on to the next line)
            '\tstatic int KbpsOf(int n) { return n * 8 * 44100 / 1000; }': 2,                  # (a helper with another name)
            '\tu32 r = at3SampleRates[i] * n;': 2,                                             # (the OMA table elsewhere)
        }
        for text, line in caught.items():
            self.assertIn(line, [n for _, n, _ in self.look('Core/HLE/AtracCtx.cpp', text)], text)
        # a function named kbps working the rate out from the frame size, also outside the ATRAC files (rev-171h)
        for text in ('\tint Kbps() const {\n\t\treturn bytesPerFrame * 8 / 3;\n\t}', '\tstatic int streamKbps(int sampleSize) { return sampleSize * 11; }'):
            self.assertIn(2, [n for _, n, _ in self.look('Core/HLE/sceMpeg.cpp', text)], text)
        allowed = ('\tint Bitrate() const { return recomp_atrac_bitrate(codecType, bytesPerFrame); }     // RecompArch',
                   '\tint Bitrate() const override {\n\t\treturn track_.Bitrate();\n\t}',      # (AtracCtx.h's pass-through)
                   '\ttrack_.bitrate = recomp_atrac_bitrate(codecType, track_.bytesPerFrame);', '\ttrack->bitrate = avgBytesPerSec * 8;',
                   '\tif (bitrate == bytesPerFrame) {', '\tint Bitrate() const;', '\tx = Bitrate(a, b);',
                   'static u32 sceAtracGetBitrate(int atracID, u32 outBitrateAddr) {\n\tint bitrate = atrac->Bitrate();\n\treturn 0;\n}')
        for text in allowed:
            self.assertEqual(self.look('Core/HLE/AtracCtx.cpp', text), [], text)
        # the OMA reader: the table and two uses in AtracTrack.cpp only
        oma = '\tconst u32 at3SampleRates[3] = { 1, 2, 3 };\n\ttrack->bitrate = at3SampleRates[k] * track->bytesPerFrame;\n\tb = at3SampleRates[k];'
        self.assertEqual(self.look('Core/Util/AtracTrack.cpp', oma), [])
        self.assertTrue(self.look('Core/Util/AtracTrack.cpp', oma + '\n\tc = at3SampleRates[k];'))

    def test_what_may_stay(self):
        self.assertEqual(self.look('Core/HLE/sceGe.cpp', '// breaks the gpu/signals/suspend.prx test'), [])
        self.assertEqual(self.look('Core/HLE/sceNew.cpp', '\tload("EBOOT.BIN"); dark_mode(); BENCHMARK4; "flash0:/kd/x.prx";'), [])
        self.assertLess(len(cuts.NAMES_A_MODULE), 8)

    def test_every_cut_has_four_parts(self):
        """Other tests read CUTS as (file, first, last, instead); a cut whose first line is there twice says which one
        in PICK, never in a fifth part."""
        self.assertEqual([c for c in cuts.CUTS if len(c) != 4], [])
        firsts = [(name, first) for name, first, _, _ in cuts.CUTS]
        self.assertFalse([k for k in cuts.PICK if k not in firsts])

    def test_the_boot_program(self):
        """Renamed programs and the plain second copy on a disc aren't looked for (the owner decides about the latter)."""
        firsts = [first for name, first, *_ in cuts.CUTS if name == 'Core/PSPLoaders.cpp']
        for start in ('// Chinese translators like to rename', '\tif (!hasEncrypted) {'):
            self.assertIn(start, firsts)


if __name__ == '__main__':
    unittest.main()
