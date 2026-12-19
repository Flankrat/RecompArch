# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/patches.py (BPS, UPS, IPS, xdelta) on made-up data. The xdelta vectors
were made by xdelta3 itself (recomparch_patch make-vcdiff); the DJW test runs when
recomparch_patch is built.

  python -m unittest discover -s tools/tests      (from the repo root)
"""
import os
import struct
import sys
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import patches   # noqa: E402


def enc(n):
    """A BPS number (the inverse of patches._varint)."""
    out = bytearray()
    while True:
        x = n & 0x7F
        n >>= 7
        if n == 0:
            out.append(0x80 | x)
            return bytes(out)
        out.append(x)
        n -= 1


def bps(source, target, actions, meta=b''):
    """A BPS patch from (action, length, payload) steps: 0 SourceRead, 1 TargetRead (payload
    = bytes), 2 SourceCopy / 3 TargetCopy (payload = relative offset)."""
    p = bytearray(b'BPS1') + enc(len(source)) + enc(len(target)) + enc(len(meta)) + meta
    for action, length, payload in actions:
        p += enc(((length - 1) << 2) | action)
        if action == 1:
            p += payload
        elif action in (2, 3):
            p += enc((abs(payload) << 1) | (payload < 0))
    p += struct.pack('<II', patches.crc32(source), patches.crc32(target))
    p += struct.pack('<I', patches.crc32(bytes(p)))
    return bytes(p)


class PatchTest(unittest.TestCase):
    SRC = b'ABCDEFGHIJ'
    DST = b'ABCxyzABCABCABC'

    def patch(self):
        # every BPS action: SourceRead "ABC", TargetRead "xyz", SourceCopy "ABC" from 0,
        # TargetCopy 6 bytes from output offset 6 (overlapping: repeats "ABC")
        return bps(self.SRC, self.DST, [(0, 3, None), (1, 3, b'xyz'), (2, 3, 0), (3, 6, 6)], meta=b'note')

    def test_bps_every_action(self):
        self.assertEqual(patches.apply_bps(self.patch(), self.SRC), self.DST)
        self.assertEqual(patches.bps_info(self.patch())[:2], (10, 15))

    def test_bps_refuses_another_source(self):
        with self.assertRaises(patches.PatchError) as e:
            patches.apply_bps(self.patch(), b'ABCDEFGHIX')
        self.assertIn('another file', str(e.exception))

    def test_bps_damaged_patch(self):
        p = bytearray(self.patch())
        p[10] ^= 1
        with self.assertRaises(patches.PatchError):
            patches.apply_bps(bytes(p), self.SRC)

    def test_bps_negative_source_copy(self):
        dst = b'JIJ'
        p = bps(self.SRC, dst, [(2, 1, 9), (2, 1, -2), (2, 1, 0)])   # 9 -> J, back to I, then J
        self.assertEqual(patches.apply_bps(p, self.SRC), dst)

    def test_ips(self):
        p = b'PATCH' + b'\x00\x00\x01\x00\x02xy' + b'\x00\x00\x08\x00\x00\x00\x04Z' + b'EOF'
        self.assertEqual(patches.apply_ips(p, self.SRC), b'AxyDEFGHZZZZ')   # grows past the end
        self.assertEqual(patches.apply_ips(b'PATCH' + b'EOF' + b'\x00\x00\x04', self.SRC), b'ABCD')   # truncate
        with self.assertRaises(patches.PatchError):
            patches.apply_ips(b'PATCH\x00\x00', self.SRC)

    def test_apply_by_name(self):
        self.assertEqual(patches.apply('mod/main.dol.bps', self.patch(), self.SRC), self.DST)
        with self.assertRaises(patches.PatchError):
            patches.apply('main.dol.xdelta', b'', self.SRC)
        with self.assertRaises(patches.PatchError):
            patches.apply('game.ppf', b'', self.SRC)
        self.assertEqual(patches.target_name('rel/aaa.rel.UPS'), 'rel/aaa.rel')
        self.assertIsNone(patches.target_name('main.dol'))

    def test_ups(self):
        self.assertEqual(patches.apply_ups(ups(self.SRC, self.DST), self.SRC), self.DST)
        self.assertEqual(patches.apply_ups(ups(self.SRC, b'ABQDE'), self.SRC), b'ABQDE')   # shrinks
        with self.assertRaises(patches.PatchError) as e:
            patches.apply_ups(ups(self.SRC, self.DST), b'ABCDEFGHIX')
        self.assertIn('another file', str(e.exception))

    def test_xdelta_plain(self):
        # made by xdelta3 (recomparch_patch make-vcdiff, no secondary compression)
        src = b'The quick brown fox jumps over the lazy dog. ' * 4
        dst = b'The quick red fox jumps over the lazy cat! ' * 4
        self.assertEqual(patches.apply('x.xdelta', bytes.fromhex(VCDIFF_PLAIN), src), dst)
        with self.assertRaises(patches.PatchError) as e:
            patches.apply('x.xdelta', bytes.fromhex(VCDIFF_PLAIN), src.replace(b'lazy', b'LAZY'))
        self.assertIn('another file', str(e.exception))

    def test_xdelta_lzma(self):
        # made by xdelta3 with its LZMA secondary compression (one xz stream per section kind)
        src = lcg_bytes(4000, 1)
        dst = src[:1500] + lcg_bytes(1500, 2, b'etaoinshrdlu \n') + src[1500:3900]
        patch = bytes.fromhex(''.join(VCDIFF_LZMA))
        self.assertEqual(patch[5], 2)   # the secondary compressor: LZMA
        self.assertEqual(patches.apply_vcdiff(patch, src), dst)

    @unittest.skipUnless(patches.find_tool(), 'recomparch_patch is not built')
    def test_xdelta_huffman_through_the_tool(self):
        src = lcg_bytes(40000, 3)
        dst = src[:9000] + lcg_bytes(9000, 4, b'etaoinshrdlu \n') + src[9000:]
        import subprocess
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            s, t, p = (os.path.join(d, n) for n in ('s', 't', 'p.xdelta'))
            for path, data in ((s, src), (t, dst)):
                with open(path, 'wb') as fp:
                    fp.write(data)
            subprocess.check_call([patches.find_tool(), 'make-vcdiff', s, t, p, 'djw'], stdout=subprocess.DEVNULL)
            with open(p, 'rb') as fp:
                patch = fp.read()
        with self.assertRaises(patches.PatchError):
            patches.apply_vcdiff(patch, src)                         # DJW: not read in Python
        self.assertEqual(patches.apply('p.xdelta', patch, src), dst)   # so the tool does it


def ups(source, target):
    """A UPS patch: XOR runs, each ended by a 0 byte that stands for one unchanged byte."""
    p = bytearray(b'UPS1') + enc(len(source)) + enc(len(target))
    at = lambda b, k: b[k] if k < len(b) else 0   # noqa: E731
    i = last = 0
    while i < len(target):
        if at(source, i) == target[i]:
            i += 1
            continue
        p += enc(i - last)
        while i < len(target) and at(source, i) != target[i]:
            p.append(at(source, i) ^ target[i])
            i += 1
        p.append(0)
        i += 1
        last = i
    p += struct.pack('<II', patches.crc32(source), patches.crc32(target))
    p += struct.pack('<I', patches.crc32(bytes(p)))
    return bytes(p)


def lcg_bytes(n, seed, alphabet=None):
    """Made-up bytes (or letters of alphabet) from a simple generator, the same every run."""
    out, x = bytearray(), seed
    for _ in range(n):
        x = (x * 1103515245 + 12345) & 0xFFFFFFFF
        v = x >> 16
        out.append(alphabet[v % len(alphabet)] if alphabet else v & 0xFF)
    return bytes(out)


VCDIFF_PLAIN = 'd6c3c400000537001d812c000708049f4a3cad726564636174211a041319051b1377000f2c41'
VCDIFF_LZMA = [   # 1170 bytes
    'd6c3c4000102059e3c008906aa180787605d3ec579bcfe8b0bfd377a585a000000ff12d941020021010c0000008f98419ce0058a03bf5d00',
    '399d3d46160fd78f923a565d9be5cde8d9d325949b6c0433ad5998923cccadbafad7588eda590e0ade2f37eaec54421d54a62122535800a1',
    'a577f2a8b37f8420320f3f4ad02bdc25c33f39a28e12c5880ad6ce8fb5808bbcea992519a941a63f608c2d618d8df5303bd9ff9c53ce5309',
    'e166626234b58c8e8143f864e3fb282f17ff488fb3b7fada0edac0667ab1002b15da74eccb57107bad46adcadb3fd833affb8f039284e6cd',
    'e456a071fbfda9e8abb2136cdc0ab61391894ec51b6f814266daa089d3469ae74cfe6cdd7cf58cfc35399bed856ec587754ffce5dac4c9d2',
    '6b0b03572d9b5427691af6ec3c1d95e42cccb7831de8f8e5af11905af48d18b2fb87a251106c24f2651bf11dbd0851f705e304508ea43676',
    '50802940d5ff6b67382171f991e684ff2afd6ae79280f375568d5349cf3a8a5127dcaaafe4799501f2909d7bc583f57d7df7ab27608a11e1',
    '83f1c1a118c2ebf72345ef48f99d001e94cc9eab046cd880b65bdf592a1320a515e33f9b27920ae897259b30257a2a053e2f504390100c2b',
    'fb65607947360def72984b4a367840c29f177e963fef2ec13eadc524ff1a3a7ff1971011a5311694a03559e8af171ebe7a04c450398230f5',
    'f8b48791cd74680dd6919c433b749687bcbde05407582b9e7109f2c9b3bc5e16525996132c12490730ab5a155b75bd86993a0d027ceb9ec8',
    'c94850ddccf759c655019cc67febfdf808fd630454a270882d05f2d758842a9febcdd6b5637c0bf821ac87993a86605cf569eae7647e7221',
    '1c3c3d597491c0b912ba401bdbae6962769695b42159c77ed4ce25e2378c50dcb04367b030c8fc8d23f9a7b4c9f48cfcbb1270cafe4e3d28',
    'e897fbf51255f81478a9e5bba243acd9d8a57cc5a15bc1c9b04c799f89c5aee1e231ad79e823b465b583dfbc84b1a86c551954f3b21f008c',
    '20731fac8fdc0ecff68adde0e7731d76faa771f36264268eb729b25bb936f027da3cf8f688d27fe8f260c59ab1c572654940e3373756fa3a',
    'b9b73ea7f26559afcdd6bcf511b34779c81bf54289c71fd77c50437f31eb53e16561947de217fd3e5a8e953e10592be87dafbdd009298045',
    '7e594eff38fb91c63821927d5994634b673f57fc98ea30bc1154be0eadc36e9456c009f480aaef505b040e1251433a134800e192d91f883b',
    '4098af3301bf997229b8ddae730a79d34aa34385fd554e0b67299583972563ff98d61f349c4d8325a882a44d13cf3a9480306573f23ddb53',
    '58ad5f4bb7f084f3389c5ff16a7f7bd657bcafb17bfa6239a101b0d8128a632b156d7edc44ae8ea4ca850e98f4e8816663aceac457dbfc9e',
    '8ab04f93112b0a41fd377a585a000000ff12d941020021010c0000008f98419c010040138b5c0181282401812324017454013a54014a3401',
    '4d44015434018105240153240126240145440113640824015524017d340e650138641024112412640413926022fd377a585a000000ff12d9',
    '41020021010c0000008f98419c01002100811f7f0f491181136f8110863586741782142d825d815564208721825281118b5c',
]


class FindToolTest(unittest.TestCase):
    """find_tool lists the Windows program only where Python runs on Windows: a checkout on
    /mnt/c seen from WSL holds recomparch_patch.exe too, which a Linux process can't run."""

    def find(self, os_name):
        with mock.patch.object(patches.os, 'name', os_name), \
                mock.patch.object(patches.os.path, 'isfile', lambda path: True), \
                mock.patch.object(patches.glob, 'glob', lambda pattern: []):
            return patches.find_tool()

    def test_windows_prefers_the_exe(self):
        self.assertEqual(os.path.basename(self.find('nt')), 'recomparch_patch.exe')

    def test_elsewhere_skips_the_exe(self):
        self.assertEqual(os.path.basename(self.find('posix')), 'recomparch_patch')


if __name__ == '__main__':
    unittest.main()
