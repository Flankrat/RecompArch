# SPDX-License-Identifier: GPL-3.0-or-later
"""Binary patch files a code mod brings for main.dol or a code module: BPS, UPS, IPS, xdelta.

  python tools/patches.py PATCH SOURCE [--out TARGET]
      applies PATCH (.bps, .ups, .ips, .xdelta/.vcdiff) to SOURCE; prints what it did,
      writes TARGET with --out
  python tools/patches.py --help

BPS (byuu's format, the usual one for DOL patches): "BPS1", sizes, then actions that copy
from the source, from the patch, or from earlier output, and three CRC32s at the end (source,
target, patch). The source CRC says which file a patch is for, so a .bps is checked against
the file before it is applied, and the result against the target CRC.
UPS (byuu's older format): "UPS1", sizes, then blocks that skip unchanged bytes and XOR the
changed ones in, and the same three CRC32s.
IPS: "PATCH", then records (3-byte offset, 2-byte size, data; size 0: a run of one byte),
"EOF", and an optional 3-byte size to cut the file to. IPS has no checks, so it is only
used for a file it is named after (main.dol.ips).
xdelta: VCDIFF (RFC 3284) as xdelta3 writes it: windows of ADD/RUN/COPY instructions over
the source and the output so far, with an Adler-32 per window (xdelta3's extension), so a
patch for another file is caught. Read here when its sections are stored plain or with
xdelta3's LZMA secondary compression; its Huffman ones (DJW, FGK) are decoded by the
program's own code: out/recomparch_patch (built with the project, runtime/mods/patch_apply.cpp).

The program applies patches for disc files when it loads them (runtime/mods/mods.cpp, same
formats); tools/stage.py applies a mod's patches for main.dol and code modules at build
time. Tests in tools/tests/test_patches.py.
"""
import glob
import lzma
import os
import struct
import subprocess
import sys
import tempfile
import zlib


class PatchError(Exception):
    pass


# The biggest result a patch may have here: main.dol or a code module, which must fit the console's
# memory (24 MB; 88 MB on the Wii). A patch says its result's size itself, and a few bytes can stand
# for any size. (runtime/mods/patch_apply.h has the limits for a disc's files and whole images.)
MAX_RESULT = 256 << 20
TOO_BIG = 'the patch says its result is bigger than any program: it is damaged'


def crc32(data):
    return zlib.crc32(data) & 0xFFFFFFFF


# ---------------------------------------------------------------- BPS

def _varint(p, pos):
    """BPS number at p[pos]: (value, next position)."""
    data, shift = 0, 1
    while True:
        if pos >= len(p):
            raise PatchError('BPS patch ends inside a number')
        x = p[pos]
        pos += 1
        data += (x & 0x7F) * shift
        if data >> 64:
            raise PatchError('BPS patch has a damaged number')
        if x & 0x80:
            return data, pos
        shift <<= 7
        data += shift


def bps_info(patch):
    """(source size, target size, source CRC32, target CRC32) of a BPS patch."""
    if patch[:4] != b'BPS1' or len(patch) < 4 + 3 + 12:
        raise PatchError('not a BPS patch (no BPS1 header)')
    src_size, pos = _varint(patch, 4)
    dst_size, pos = _varint(patch, pos)
    src_crc, dst_crc, patch_crc = struct.unpack_from('<III', patch, len(patch) - 12)
    if crc32(patch[:-4]) != patch_crc:
        raise PatchError('BPS patch is damaged (its own checksum does not match)')
    return src_size, dst_size, src_crc, dst_crc


def apply_bps(patch, source):
    """The target of a BPS patch applied to source. Raises PatchError when the source isn't
    the file the patch was made for, or the result doesn't match its checksum."""
    src_size, dst_size, src_crc, dst_crc = bps_info(patch)
    if len(source) != src_size or crc32(source) != src_crc:
        raise PatchError(f'made for another file (expects {src_size} bytes, CRC32 {src_crc:08X}; '
                         f'this one has {len(source)} bytes, CRC32 {crc32(source):08X})')
    pos = 4
    _, pos = _varint(patch, pos)               # source size
    _, pos = _varint(patch, pos)               # target size
    meta, pos = _varint(patch, pos)            # metadata length (skipped)
    pos += meta
    if dst_size > MAX_RESULT:
        raise PatchError(TOO_BIG)
    out = bytearray()
    src_rel = dst_rel = 0                      # SourceCopy / TargetCopy positions
    end = len(patch) - 12
    while pos < end:
        data, pos = _varint(patch, pos)
        action, length = data & 3, (data >> 2) + 1
        if len(out) + length > dst_size:
            raise PatchError('BPS patch is damaged (it writes past its result)')
        if action == 0:                        # SourceRead: the source at the output position
            o = len(out)
            out += source[o:o + length]
        elif action == 1:                      # TargetRead: bytes from the patch
            out += patch[pos:pos + length]
            pos += length
        else:
            d, pos = _varint(patch, pos)
            delta = -(d >> 1) if d & 1 else d >> 1
            if action == 2:                    # SourceCopy: from anywhere in the source
                src_rel += delta
                if src_rel < 0:
                    raise PatchError('BPS patch is damaged (it reads before the file)')
                out += source[src_rel:src_rel + length]
                src_rel += length
            else:                              # TargetCopy: from earlier output (may overlap)
                dst_rel += delta
                if not 0 <= dst_rel < len(out):
                    raise PatchError('BPS patch is damaged (it copies what is not there yet)')
                for _ in range(length):
                    out.append(out[dst_rel])
                    dst_rel += 1
    if len(out) != dst_size or crc32(bytes(out)) != dst_crc:
        raise PatchError('the patched file does not match the patch\'s checksum')
    return bytes(out)


# ---------------------------------------------------------------- IPS

def apply_ips(patch, source):
    """The target of an IPS patch applied to source."""
    if patch[:5] != b'PATCH':
        raise PatchError('not an IPS patch (no PATCH header)')
    out = bytearray(source)
    pos = 5
    while True:
        if pos + 3 > len(patch):
            raise PatchError('IPS patch ends without EOF')
        if patch[pos:pos + 3] == b'EOF':
            pos += 3
            break
        off = int.from_bytes(patch[pos:pos + 3], 'big')
        size = int.from_bytes(patch[pos + 3:pos + 5], 'big')
        pos += 5
        if size:
            data = patch[pos:pos + size]
            pos += size
        else:                                  # run: 2-byte count, 1 byte value
            count = int.from_bytes(patch[pos:pos + 2], 'big')
            data = patch[pos + 2:pos + 3] * count
            pos += 3
        if off + len(data) > len(out):
            out.extend(bytes(off + len(data) - len(out)))
        out[off:off + len(data)] = data
    if pos + 3 <= len(patch):                  # truncate to this size
        del out[int.from_bytes(patch[pos:pos + 3], 'big'):]
    return bytes(out)


# ---------------------------------------------------------------- UPS

def apply_ups(patch, source):
    """The target of a UPS patch applied to source (checked like BPS)."""
    if patch[:4] != b'UPS1' or len(patch) < 4 + 2 + 12:
        raise PatchError('not a UPS patch (no UPS1 header)')
    src_crc, dst_crc, patch_crc = struct.unpack_from('<III', patch, len(patch) - 12)
    if crc32(patch[:-4]) != patch_crc:
        raise PatchError('UPS patch is damaged (its own checksum does not match)')
    src_size, pos = _varint(patch, 4)
    dst_size, pos = _varint(patch, pos)
    if len(source) != src_size or crc32(source) != src_crc:
        raise PatchError(f'made for another file (expects {src_size} bytes, CRC32 {src_crc:08X}; '
                         f'this one has {len(source)} bytes, CRC32 {crc32(source):08X})')
    if dst_size > MAX_RESULT:
        raise PatchError(TOO_BIG)
    # the target starts as the source cut or zero-padded to its size; each block skips
    # unchanged bytes, then XORs patch bytes in up to a 0 byte (one unchanged byte)
    out = bytearray(source[:dst_size]) + bytes(max(0, dst_size - len(source)))
    o, end = 0, len(patch) - 12
    while pos < end:
        skip, pos = _varint(patch, pos)
        o += skip
        while pos < end:
            x = patch[pos]
            pos += 1
            if o < dst_size:
                out[o] ^= x
            o += 1
            if not x:
                break
    if crc32(bytes(out)) != dst_crc:
        raise PatchError('the patched file does not match the patch\'s checksum')
    return bytes(out)


# ---------------------------------------------------------------- xdelta (VCDIFF)

def _vc_int(p, pos):
    """VCDIFF number: base 128, most significant first, high bit set on all but the last."""
    v = 0
    while True:
        if pos >= len(p):
            raise PatchError('xdelta patch ends inside a number')
        x = p[pos]
        pos += 1
        v = (v << 7) | (x & 0x7F)
        if not x & 0x80:
            return v, pos


def _code_table():
    """RFC 3284's default instruction table: 256 entries of ((type, size, mode), (type,
    size, mode)); type 0 none, 1 ADD, 2 RUN, 3 COPY; size 0: the size follows in the data."""
    t = [((2, 0, 0), (0, 0, 0))]                                     # RUN
    t += [((1, s, 0), (0, 0, 0)) for s in range(18)]                 # ADD 0, 1-17
    for m in range(9):                                               # COPY 0, 4-18, per mode
        t += [((3, s, m), (0, 0, 0)) for s in [0] + list(range(4, 19))]
    for m in range(6):                                               # ADD 1-4 + COPY 4-6
        t += [((1, a, 0), (3, c, m)) for a in range(1, 5) for c in range(4, 7)]
    for m in range(6, 9):                                            # ADD 1-4 + COPY 4
        t += [((1, a, 0), (3, 4, m)) for a in range(1, 5)]
    t += [((3, 4, m), (1, 1, 0)) for m in range(9)]                  # COPY 4 + ADD 1
    assert len(t) == 256
    return t


_TABLE = _code_table()
_SECONDARY = {1: 'DJW', 2: 'LZMA', 16: 'FGK'}   # xdelta3's secondary compressor ids


def _adler32(data):
    return zlib.adler32(data) & 0xFFFFFFFF


def apply_vcdiff(patch, source):
    """The target of an xdelta (VCDIFF) patch applied to source. Raises PatchError for a
    wrong source (window checksum), a damaged patch, or Huffman-compressed sections
    (apply() hands those to recomparch_patch)."""
    if patch[:3] != b'\xD6\xC3\xC4':
        raise PatchError('not an xdelta/VCDIFF patch')
    hdr, pos = patch[4], 5
    secondary = None
    if hdr & 1:                                 # VCD_DECOMPRESS: the secondary compressor
        secondary = patch[pos]
        pos += 1
    if hdr & 2:                                 # VCD_CODETABLE: a custom table (xdelta3 never writes one)
        raise PatchError('xdelta patch with its own code table (not supported)')
    if hdr & 4:                                 # VCD_APPHEADER: xdelta3's file names, skipped
        n, pos = _vc_int(patch, pos)
        pos += n
    out = bytearray()
    # xdelta3's LZMA: one xz stream per section kind (data, instructions, addresses) for the
    # whole patch, flushed (not ended) after every window, so the decoders live across windows
    unxz = [None, None, None]
    while pos < len(patch):
        win = patch[pos]
        pos += 1
        seg = b''
        if win & 3:                             # VCD_SOURCE / VCD_TARGET: the segment it copies from
            seg_len, pos = _vc_int(patch, pos)
            seg_pos, pos = _vc_int(patch, pos)
            base = source if win & 1 else out
            if seg_pos + seg_len > len(base):
                raise PatchError('made for another file (the patch reads past the end of it)')
            seg = bytes(base[seg_pos:seg_pos + seg_len])
        _, pos = _vc_int(patch, pos)            # length of the delta encoding
        tgt_len, pos = _vc_int(patch, pos)
        if len(out) + tgt_len > MAX_RESULT:
            raise PatchError(TOO_BIG)
        delta_ind = patch[pos]
        pos += 1
        lens = []
        for _ in range(3):                      # data, instructions, addresses
            n, pos = _vc_int(patch, pos)
            lens.append(n)
        cksum = None
        if win & 4:                             # VCD_ADLER32 (xdelta3): of this window's output
            cksum = struct.unpack_from('>I', patch, pos)[0]
            pos += 4
        sections = []
        for k, n in enumerate(lens):
            sec = patch[pos:pos + n]
            pos += n
            if delta_ind & (1 << k):            # compressed with the secondary compressor
                name = _SECONDARY.get(secondary, f'id {secondary}')
                if name != 'LZMA':
                    raise PatchError(f'xdelta patch with {name} secondary compression (needs recomparch_patch)')
                size, sp = _vc_int(sec, 0)
                try:
                    if unxz[k] is None:
                        unxz[k] = lzma.LZMADecompressor(format=lzma.FORMAT_XZ)
                    if size > MAX_RESULT:
                        raise PatchError(TOO_BIG)
                    sec = unxz[k].decompress(sec[sp:], size + 1)   # (one more than announced: damaged)
                except lzma.LZMAError as e:
                    raise PatchError(f'xdelta patch is damaged ({e})')
                if len(sec) != size:
                    raise PatchError('xdelta patch is damaged (section size)')
            sections.append(sec)
        out += _vc_window(seg, tgt_len, *sections)
        if cksum is not None and _adler32(bytes(out[-tgt_len:]) if tgt_len else b'') != cksum:
            raise PatchError('made for another file (an xdelta window checksum does not match)')
    return bytes(out)


def _vc_window(seg, tgt_len, data, inst, addr):
    """One window's output: the instructions run over the segment and the new output."""
    t = bytearray()
    near, same, slot = [0] * 4, [0] * (3 * 256), 0   # the address caches (s_near 4, s_same 3)
    dp = ip = ap = 0
    n = len(seg)
    while ip < len(inst):
        code = inst[ip]
        ip += 1
        for typ, size, mode in _TABLE[code]:
            if typ == 0:
                continue
            if size == 0:
                size, ip = _vc_int(inst, ip)
            if len(t) + size > tgt_len:
                raise PatchError('xdelta patch is damaged (window size)')
            if typ == 1:                        # ADD: bytes from the data section
                t += data[dp:dp + size]
                dp += size
            elif typ == 2:                      # RUN: one data byte, size times
                t += data[dp:dp + 1] * size
                dp += 1
            else:                               # COPY from the segment + output so far
                here = n + len(t)
                if mode == 0:
                    a, ap = _vc_int(addr, ap)
                elif mode == 1:
                    v, ap = _vc_int(addr, ap)
                    a = here - v
                elif mode < 6:
                    v, ap = _vc_int(addr, ap)
                    a = near[mode - 2] + v
                else:
                    a = same[(mode - 6) * 256 + addr[ap]]
                    ap += 1
                if not 0 <= a < here:
                    raise PatchError('xdelta patch is damaged (it copies what is not there)')
                near[slot] = a
                slot = (slot + 1) % 4
                same[a % (3 * 256)] = a
                for i in range(size):           # byte by byte: a copy may overlap its output
                    s = a + i
                    t.append(seg[s] if s < n else t[s - n])
    if len(t) != tgt_len:
        raise PatchError('xdelta patch is damaged (window size)')
    return t


def find_tool():
    """recomparch_patch built with the project (out/ or a build folder's out/), or None."""
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    # (the Windows program only where this Python runs on Windows: under WSL a checkout on
    # /mnt/c holds both builds, and the .exe is not what a Linux process should run)
    names = ['recomparch_patch.exe', 'recomparch_patch'] if os.name == 'nt' else ['recomparch_patch']
    for d in [os.path.join(root, 'out')] + sorted(glob.glob(os.path.join(root, 'build', '*', 'out'))):
        for n in names:
            if os.path.isfile(os.path.join(d, n)):
                return os.path.join(d, n)
    return None


def apply_with_tool(name, patch, source):
    """Applies a patch with recomparch_patch (the program's own patch code)."""
    tool = find_tool()
    if not tool:
        raise PatchError('needs recomparch_patch: build the project once (cmake --build ... --target recomparch_patch)')
    with tempfile.TemporaryDirectory() as d:
        p = os.path.join(d, 'patch' + os.path.splitext(name)[1])
        s, o = os.path.join(d, 'source'), os.path.join(d, 'out')
        for path, data in ((p, patch), (s, source)):
            with open(path, 'wb') as fp:
                fp.write(data)
        r = subprocess.run([tool, 'apply', p, s, o], capture_output=True, text=True)
        if r.returncode:
            msg = r.stderr.strip().split(': ', 1)[-1] or 'failed'
            raise PatchError(msg)
        with open(o, 'rb') as fp:
            return fp.read()


PATCH_EXTS = ('.bps', '.ups', '.ips', '.xdelta', '.xdelta3', '.vcdiff')


def target_name(name):
    """The file a patch is named after ("rel/aaa.rel.bps" -> "rel/aaa.rel"), or None."""
    low = name.lower()
    return next((name[:-len(e)] for e in PATCH_EXTS if low.endswith(e)), None)


def apply(path_or_name, patch, source):
    """Applies a patch, the format chosen by the file name's extension. PatchError for one that
    can't be applied, however it is damaged (callers go on without it)."""
    try:
        return _apply(path_or_name, patch, source)
    except (IndexError, ValueError, OverflowError, struct.error) as e:   # it ends in the middle of something
        raise PatchError(f'the patch is damaged ({e})') from None


def _apply(path_or_name, patch, source):
    name = path_or_name.lower()
    if name.endswith('.bps'):
        return apply_bps(patch, source)
    if name.endswith('.ups'):
        return apply_ups(patch, source)
    if name.endswith('.ips'):
        return apply_ips(patch, source)
    if name.endswith(('.xdelta', '.xdelta3', '.vcdiff')):
        try:
            return apply_vcdiff(patch, source)
        except PatchError as e:
            if 'recomparch_patch' not in str(e):
                raise
            return apply_with_tool(path_or_name, patch, source)
    raise PatchError(f'{path_or_name}: patch format not supported (BPS, UPS, IPS and xdelta are)')


def main(argv):
    if not argv or '-h' in argv or '--help' in argv:
        print(__doc__)
        return 0
    out_path = None
    if '--out' in argv:
        i = argv.index('--out')
        out_path = argv[i + 1]
        argv = argv[:i] + argv[i + 2:]
    patch_path, src_path = argv[0], argv[1]
    patch, src = open(patch_path, 'rb').read(), open(src_path, 'rb').read()
    try:
        out = apply(patch_path, patch, src)
    except PatchError as e:
        print(f'{patch_path}: {e}', file=sys.stderr)
        return 1
    changed = sum(1 for a, b in zip(src, out) if a != b) + abs(len(out) - len(src))
    print(f'{patch_path}: {len(src)} -> {len(out)} bytes, {changed} bytes differ')
    if out_path:
        open(out_path, 'wb').write(out)
        print(f'wrote {out_path}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
