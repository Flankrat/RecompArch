# SPDX-License-Identifier: GPL-3.0-or-later
"""LZX decompression: the Microsoft LZX of CAB files and of compressed Xbox 360 executables.

  import lzx
  data = lzx.decompress(stream, window_bits, out_size)          # the whole output
  data = lzx.decompress(stream, window_bits, out_size, limit=n) # stops once n bytes are out
  python tools/lzx.py --cab FILE.cab OUT   unpacks the first file of an LZX CAB (a test: Windows'
                                           makecab /D CompressionType=LZX makes them)
  python tools/lzx.py --help

tools/game_icon.py uses it for an Xbox 360 default.xex whose image is "normally" compressed:
the title picture sits in the compressed image, so the image is decompressed up to it.

The format (as libmspack's lzxd reads it, which Xbox 360 tools use too):
- bits are read from 16-bit little-endian words, most significant bit first;
- the stream starts with 1 bit (E8 translation on) and, if set, a 32-bit file size;
- output comes in frames of 32 KB; at each frame's end the input skips to the next word;
- blocks (3-bit type, 24-bit output length) are verbatim (Huffman literals and matches),
  aligned (the same, with a small tree for the low 3 bits of long offsets) or uncompressed
  (bytes as they are, after 1-16 bits of padding and the three repeat offsets);
- the Huffman code lengths are sent as differences from the previous block's, with a small
  "pretree" code;
- a match is (length, offset); offsets 0-2 mean the last three offsets used (R0, R1, R2);
- with E8 translation on, x86 CALL targets (E8 then 4 bytes) were made relative before
  compressing and are turned back per frame (only in the first 1 GB and frames over 10 bytes).
"""
import struct
import sys

FRAME = 32768                   # output bytes per frame
NUM_CHARS = 256                 # main tree: literals first, then (position slot, length) pairs
PRETREE_NUM, LENGTH_NUM, ALIGNED_NUM = 20, 249, 8
VERBATIM, ALIGNED, UNCOMPRESSED = 1, 2, 3
FAST = 10                       # Huffman codes up to this long are decoded with one table lookup

# extra bits and base offset of each position slot (libmspack's tables). These tables are
# LZX format constants: any implementation must reproduce them to read the format.
EXTRA_BITS, POSITION_BASE = [], []
_j = 0
for _i in range(0, 52, 2):
    EXTRA_BITS += [_j, _j]
    if _i and _j < 17:
        _j += 1
_b = 0
for _i in range(52):
    POSITION_BASE.append(_b)
    _b += 1 << EXTRA_BITS[_i]
POSITION_SLOTS = {15: 30, 16: 32, 17: 34, 18: 36, 19: 38, 20: 42, 21: 50}


class LzxError(Exception):
    pass


class _Bits:
    """The input: bits from 16-bit little-endian words (buf holds n not yet used bits)."""

    def __init__(self, data):
        self.d, self.p, self.buf, self.n = data, 0, 0, 0

    def ensure(self, k):
        d = self.d
        while self.n < k:
            p = self.p
            # past the end: zeros (the last word may be cut short; real overruns fail later)
            w = d[p] | d[p + 1] << 8 if p + 1 < len(d) else (d[p] if p < len(d) else 0)
            self.p = p + 2
            self.buf = (self.buf << 16) | w
            self.n += 16

    def drop(self, k):
        self.n -= k
        self.buf &= (1 << self.n) - 1

    def read(self, k):
        if not k:
            return 0
        if self.n < k:
            self.ensure(k)
        v = self.buf >> (self.n - k)
        self.n -= k
        self.buf &= (1 << self.n) - 1
        return v


def _table(lens):
    """A decoder for canonical Huffman code lengths: (fast, slow). fast[first FAST bits] is
    symbol << 5 | length for short codes, -1 where a longer code starts, None for unused;
    slow[(length, code)] is the symbol of a longer code."""
    fast, slow = [None] * (1 << FAST), {}
    code = 0
    order = sorted((l, s) for s, l in enumerate(lens) if l)
    last = 0
    for l, s in order:
        code <<= l - last
        last = l
        if code >> l:
            raise LzxError('bad Huffman code lengths')
        if l <= FAST:
            start = code << (FAST - l)
            fast[start:start + (1 << (FAST - l))] = [s << 5 | l] * (1 << (FAST - l))
        else:
            slow[(l, code)] = s
            fast[code >> (l - FAST)] = -1
        code += 1
    return fast, slow


def _symbol(bits, table):
    """The next symbol of a Huffman code."""
    if bits.n < 16:
        bits.ensure(16)
    v = bits.buf >> (bits.n - 16)   # the next 16 bits
    e = table[0][v >> (16 - FAST)]
    if e is not None and e >= 0:
        bits.drop(e & 31)
        return e >> 5
    slow = table[1]
    for l in range(FAST + 1, 17):
        s = slow.get((l, v >> (16 - l)))
        if s is not None:
            bits.drop(l)
            return s
    raise LzxError('bad Huffman code in the data')


def _read_lengths(bits, lens, first, last):
    """Code lengths lens[first:last], sent as differences from the previous ones."""
    pre = _table([bits.read(4) for _ in range(PRETREE_NUM)])
    x = first
    while x < last:
        z = _symbol(bits, pre)
        if z == 17:     # a run of zeros
            for _ in range(bits.read(4) + 4):
                if x < last:
                    lens[x] = 0
                x += 1
        elif z == 18:   # a longer run of zeros
            for _ in range(bits.read(5) + 20):
                if x < last:
                    lens[x] = 0
                x += 1
        elif z == 19:   # a run of one length
            y = bits.read(1) + 4
            z = (lens[x] - _symbol(bits, pre)) % 17
            for _ in range(y):
                if x < last:
                    lens[x] = z
                x += 1
        else:
            lens[x] = (lens[x] - z) % 17
            x += 1


def decompress(data, window_bits, out_size, limit=None):
    """The output of an LZX stream (data: bytes) with a 2^window_bits window, out_size bytes
    long; with limit, decoding stops at the first frame end at or past limit bytes (the
    result is then shorter)."""
    if window_bits not in POSITION_SLOTS:
        raise LzxError(f'window of 2^{window_bits} bytes is not an LZX size')
    main_n = NUM_CHARS + POSITION_SLOTS[window_bits] * 8
    stop = out_size if limit is None else min(out_size, limit)
    bits = _Bits(data)
    out = bytearray()           # the output as decoded (matches copy from it)
    result = bytearray()        # the output after E8 translation
    main_lens, length_lens = [0] * main_n, [0] * LENGTH_NUM
    main = length = aligned = None
    r0 = r1 = r2 = 1
    block_type, remaining, block_len = 0, 0, 0
    intel_size = 0
    intel_started = False
    if bits.read(1):            # E8 translation, with the "file size" it uses
        intel_size = bits.read(16) << 16 | bits.read(16)
    frame = 0
    while len(result) < stop:
        frame_size = min(FRAME, out_size - len(out))
        frame_end = len(out) + frame_size
        while len(out) < frame_end:
            if not remaining:
                # a new block
                if block_type == UNCOMPRESSED and block_len & 1:
                    bits.p += 1   # an odd uncompressed block is followed by a padding byte
                block_type = bits.read(3)
                remaining = block_len = bits.read(16) << 8 | bits.read(8)
                if block_type == ALIGNED:
                    aligned = _table([bits.read(3) for _ in range(ALIGNED_NUM)])
                if block_type in (VERBATIM, ALIGNED):
                    _read_lengths(bits, main_lens, 0, NUM_CHARS)
                    _read_lengths(bits, main_lens, NUM_CHARS, main_n)
                    main = _table(main_lens)
                    if main_lens[0xE8]:
                        intel_started = True
                    _read_lengths(bits, length_lens, 0, LENGTH_NUM)
                    length = _table(length_lens)
                elif block_type == UNCOMPRESSED:
                    intel_started = True
                    # 1-16 bits of padding up to the next word, then R0-R2 as bytes
                    used = bits.p * 8 - bits.n
                    bits.p, bits.buf, bits.n = (used // 16 + 1) * 2, 0, 0
                    if bits.p + 12 > len(data):
                        raise LzxError('the data ends inside a block header')
                    r0, r1, r2 = struct.unpack_from('<III', data, bits.p)
                    bits.p += 12
                else:
                    raise LzxError(f'block type {block_type} is not an LZX block')
                if not remaining:
                    raise LzxError('empty block')
            run = min(remaining, frame_end - len(out))
            start = len(out)
            if block_type == UNCOMPRESSED:
                if bits.p + run > len(data):
                    raise LzxError('the data ends inside an uncompressed block')
                out += data[bits.p:bits.p + run]
                bits.p += run
            else:
                target = start + run
                is_aligned = block_type == ALIGNED
                while len(out) < target:
                    sym = _symbol(bits, main)
                    if sym < NUM_CHARS:
                        out.append(sym)
                        continue
                    sym -= NUM_CHARS
                    n = sym & 7
                    if n == 7:
                        n += _symbol(bits, length)
                    n += 2
                    slot = sym >> 3
                    if slot > 2:      # a new offset
                        if slot == 3:
                            off = 1
                        else:
                            extra = EXTRA_BITS[slot]
                            off = POSITION_BASE[slot] - 2
                            if not is_aligned:
                                off += bits.read(extra)
                            elif extra > 3:   # the low 3 bits from the aligned tree
                                off += bits.read(extra - 3) << 3
                                off += _symbol(bits, aligned)
                            elif extra == 3:
                                off += _symbol(bits, aligned)
                            else:
                                off += bits.read(extra)
                        r0, r1, r2 = off, r0, r1
                    elif slot == 0:
                        off = r0
                    elif slot == 1:
                        off, r1 = r1, r0
                        r0 = off
                    else:
                        off, r2 = r2, r0
                        r0 = off
                    have = len(out)
                    if off > have:    # before the start: an empty window holds zeros
                        pad = min(n, off - have)
                        out += bytes(pad)
                        n -= pad
                        if not n:
                            continue
                        have = len(out)
                    src = have - off
                    if off >= n:
                        out += out[src:src + n]
                    else:             # overlapping: the last off bytes repeat
                        piece = out[src:]
                        out += (piece * (n // off + 1))[:n]
            done = len(out) - start
            if done > remaining:
                raise LzxError('a match runs past its block')
            remaining -= done
        if len(out) != frame_end:
            raise LzxError('a match runs past the frame end')
        bits.drop(bits.n & 15)   # the next frame starts at a word
        chunk = out[frame_end - frame_size:frame_end]
        if intel_started and intel_size and frame < 32768 and frame_size > 10:
            chunk = _e8(chunk, frame * FRAME, intel_size)
        result += chunk
        frame += 1
    return bytes(result[:stop] if limit is not None else result)


def _e8(chunk, curpos, size):
    """Turns relative x86 CALL targets (E8 then 4 bytes) of a frame back into absolute ones."""
    buf = bytearray(chunk)
    end = len(buf) - 10
    i = buf.find(0xE8, 0, end)
    while i != -1:
        pos = curpos + i
        abs_off = struct.unpack_from('<i', buf, i + 1)[0]
        if -pos <= abs_off < size:
            rel = abs_off - pos if abs_off >= 0 else abs_off + size
            struct.pack_into('<I', buf, i + 1, rel & 0xFFFFFFFF)
        i = buf.find(0xE8, i + 5, end)
    return buf


def cab_first_file(path):
    """(name, bytes) of the first file of a CAB whose first folder is LZX-compressed."""
    with open(path, 'rb') as fp:
        d = fp.read()
    if d[:4] != b'MSCF':
        raise LzxError('not a CAB file')
    files_off, = struct.unpack_from('<I', d, 16)
    nfolders, nfiles, flags = struct.unpack_from('<HHH', d, 26)
    p = 36
    res_folder = res_data = 0
    if flags & 4:   # reserved space sizes
        res_header, res_folder, res_data = struct.unpack_from('<HBB', d, 36)
        p += 4 + res_header
    data_off, ndata, comp = struct.unpack_from('<IHH', d, p)
    if comp & 0xF != 3:
        raise LzxError('the CAB folder is not LZX-compressed')
    window_bits = (comp >> 8) & 0x1F
    size, = struct.unpack_from('<I', d, files_off)
    name = d[files_off + 16:d.index(b'\0', files_off + 16)].decode('ascii', 'replace')
    stream, q = bytearray(), data_off
    total = 0
    for _ in range(ndata):   # the data blocks: their compressed bytes form one stream
        _, cbytes, ubytes = struct.unpack_from('<IHH', d, q)
        q += 8 + res_data
        stream += d[q:q + cbytes]
        q += cbytes
        total += ubytes
    return name, decompress(bytes(stream), window_bits, min(size, total) if size else total)


def main(argv):
    if len(argv) != 4 or argv[1] != '--cab':
        print(__doc__)
        return 0 if len(argv) > 1 and argv[1] in ('-h', '--help') else 1
    name, data = cab_first_file(argv[2])
    with open(argv[3], 'wb') as fp:
        fp.write(data)
    print(f'{name}: {len(data)} bytes')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
