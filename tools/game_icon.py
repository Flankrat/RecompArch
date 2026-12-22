# SPDX-License-Identifier: GPL-3.0-or-later
"""The program's icon from the game itself: its disc banner (GameCube) or channel icon (Wii).

  python tools/game_icon.py INSTALL OUT_DIR       writes OUT_DIR/icon.ico and icon.png
  python tools/game_icon.py INSTALL OUT_DIR --parts '[{"texture": "x.tpl", "band": 0}]'
                                                  the pictures a recipe's "icon" names
  python tools/game_icon.py INSTALL OUT_DIR --or-placeholder
                                                  a plain grey disc when the game has no
                                                  picture that can be read
  python tools/game_icon.py INSTALL --list        lists what the banner holds (Wii: the
                                                  icon's images)
  python tools/game_icon.py --help

INSTALL is an installed game (game/<game ID>/, with files/opening.bnr). tools/build_generated.py
runs this into generated/<game>/ (never committed: it is the game's own picture), and CMake
puts icon.ico into the standalone program's exe (Windows) and copies icon.png next to it.

GameCube: opening.bnr ("BNR1"/"BNR2") holds a 96x32 RGB5A3 picture at 0x20, the one the
GameCube's memory card screen shows.
Wii: opening.bnr is an IMET header with a U8 archive at 0x600; its meta/icon.bin (an IMD5
header, then LZ77 or plain) is another U8 archive whose arc/timg/*.tpl are the Wii Menu
icon's pictures. The icon is a layout of those pictures (arc/blyt); here the most detailed
picture of it is taken: one named "logo" for the release's region, else the one with the most
colours. When that is wrong (a logo kept in one texture with other pieces), the recipe names
the pictures: "icon": [{"texture": "<name>.tpl", "band": n, "regions": "EP"}, ...], stacked
top to bottom ("band": the n-th picture of a texture holding several above each other,
split at fully transparent rows; "regions": the game ID 4th characters it is for). A part
without "texture" is the game's own picture, and any part can take "crop": [x, y, w, h]:
the GameCube banner is a 3:1 strip, so a recipe can pick a square of it
("icon": [{"crop": [4, 0, 32, 32]}]) instead of a letterboxed strip.
Xbox 360: the title picture in the header of the disc's nxeart package (a plain PNG). A game
without one: the title picture (PNG 0x8000) in the XDBF resource of a default.xex that isn't
encrypted, LZX-decompressed when the executable is compressed (tools/lzx.py). Nothing is
decrypted; a game with neither has no picture (--or-placeholder). Xbox: the
$$XTIMAGE section of default.xbe.
The picture keeps its proportions and is centred in a square with transparent sides, at 256,
128, 64, 48, 32 and 16 pixels (the sizes Windows uses), smoothed when it is made smaller.
"""
import json
import os
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lz   # noqa: E402

SIZES = (256, 128, 64, 48, 32, 16)


class IconError(Exception):
    pass


# ---------------------------------------------------------------- GameCube/Wii textures

def _rgb5a3(v):
    """RGBA of one RGB5A3 pixel: top bit set: RGB555 opaque, else ARGB3444."""
    if v & 0x8000:
        r, g, b = (v >> 10) & 31, (v >> 5) & 31, v & 31
        return (r << 3 | r >> 2, g << 3 | g >> 2, b << 3 | b >> 2, 255)
    a, r, g, b = (v >> 12) & 7, (v >> 8) & 15, (v >> 4) & 15, v & 15
    return (r * 17, g * 17, b * 17, a << 5 | a << 2 | a >> 1)


def _rgb565(v):
    r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
    return (r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2, 255)


def _ia8(v):
    i = v & 0xFF
    return (i, i, i, v >> 8)


def _tiles(w, h, bw, bh):
    """The pixel positions of a tiled texture in storage order: blocks of bw x bh, rows of
    blocks left to right, top to bottom."""
    for by in range(0, h, bh):
        for bx in range(0, w, bw):
            for y in range(by, by + bh):
                for x in range(bx, bx + bw):
                    yield x, y


def decode_texture(fmt, w, h, data, palette=None, pal_fmt=0):
    """RGBA rows (a list of h lists of w (r, g, b, a)) of a GameCube/Wii texture."""
    px = [[(0, 0, 0, 0)] * w for _ in range(h)]

    def put(x, y, c):
        if x < w and y < h:
            px[y][x] = c
    pal = None
    if palette is not None:
        conv = {0: _ia8, 1: _rgb565, 2: _rgb5a3}[pal_fmt]
        pal = [conv(struct.unpack_from('>H', palette, 2 * i)[0]) for i in range(len(palette) // 2)]
    if fmt in (0, 8):                                  # I4 / CI4: 8x8 blocks, 4 bits a pixel
        vals = [n for b in data for n in (b >> 4, b & 15)]
        for (x, y), v in zip(_tiles(w, h, 8, 8), vals):
            put(x, y, pal[v] if fmt == 8 else (v * 17,) * 3 + (255,))
    elif fmt in (1, 9):                                # I8 / CI8: 8x4 blocks
        for (x, y), v in zip(_tiles(w, h, 8, 4), data):
            put(x, y, pal[v] if fmt == 9 else (v, v, v, 255))
    elif fmt == 2:                                     # IA4: 8x4, alpha then intensity
        for (x, y), v in zip(_tiles(w, h, 8, 4), data):
            i, a = (v & 15) * 17, (v >> 4) * 17
            put(x, y, (i, i, i, a))
    elif fmt in (3, 4, 5):                             # IA8 / RGB565 / RGB5A3: 4x4, 16 bits
        conv = {3: _ia8, 4: _rgb565, 5: _rgb5a3}[fmt]
        vals = struct.unpack_from(f'>{len(data) // 2}H', data)
        for (x, y), v in zip(_tiles(w, h, 4, 4), vals):
            put(x, y, conv(v))
    elif fmt == 6:                                     # RGBA8: 4x4 blocks of AR then GB
        k = 0
        for by in range(0, h, 4):
            for bx in range(0, w, 4):
                blk = data[k:k + 64]
                k += 64
                for i in range(16):
                    a, r = blk[2 * i], blk[2 * i + 1]
                    g, b = blk[32 + 2 * i], blk[32 + 2 * i + 1]
                    put(bx + i % 4, by + i // 4, (r, g, b, a))
    elif fmt == 14:                                    # CMPR: 8x8 blocks of four DXT1 4x4 blocks
        k = 0
        for by in range(0, h, 8):
            for bx in range(0, w, 8):
                for sub in range(4):
                    c0, c1, bits = struct.unpack_from('>HHI', data, k)
                    k += 8
                    p0, p1 = _rgb565(c0), _rgb565(c1)
                    if c0 > c1:
                        cols = [p0, p1, tuple((2 * a + b) // 3 for a, b in zip(p0, p1)),
                                tuple((a + 2 * b) // 3 for a, b in zip(p0, p1))]
                    else:
                        cols = [p0, p1, tuple((a + b) // 2 for a, b in zip(p0, p1)), (0, 0, 0, 0)]
                    ox, oy = bx + (sub & 1) * 4, by + (sub >> 1) * 4
                    for i in range(16):
                        put(ox + i % 4, oy + i // 4, cols[(bits >> (30 - 2 * i)) & 3])
    else:
        raise IconError(f'texture format {fmt} is not read')
    return px


def tpl_images(data):
    """[(width, height, RGBA rows)] of a TPL file."""
    if data[:4] != b'\x00\x20\xAF\x30':
        raise IconError('not a TPL file')
    n, table = struct.unpack_from('>II', data, 4)
    out = []
    for i in range(n):
        img_off, pal_off = struct.unpack_from('>II', data, table + 8 * i)
        h, w, fmt, off = struct.unpack_from('>HHII', data, img_off)
        palette, pal_fmt = None, 0
        if pal_off:
            count, _, _, pal_fmt, pal_data = struct.unpack_from('>HBBII', data, pal_off)
            palette = data[pal_data:pal_data + 2 * count]
        out.append((w, h, decode_texture(fmt, w, h, data[off:], palette, pal_fmt)))
    return out


# ---------------------------------------------------------------- archives

def u8_files(data):
    """{path: bytes} of a U8 archive (Wii banners and icons)."""
    if data[:4] != b'\x55\xAA\x38\x2D':
        raise IconError('not a U8 archive')
    root = struct.unpack_from('>I', data, 4)[0]
    count = struct.unpack_from('>I', data, root + 8)[0]
    names = root + 12 * count
    out, dirs = {}, [(count, '')]   # (end index, path)
    for i in range(1, count):
        while dirs and i >= dirs[-1][0]:
            dirs.pop()
        kind, a, b = struct.unpack_from('>III', data, root + 12 * i)
        name_off = kind & 0xFFFFFF
        name = data[names + name_off:data.index(b'\0', names + name_off)].decode('ascii', 'replace')
        path = f'{dirs[-1][1]}/{name}'.lstrip('/') if dirs else name
        if kind >> 24:
            dirs.append((b, path))
        else:
            out[path] = data[a:a + b]
    return out


def unwrap(data):
    """A Wii banner part without its IMD5 header and LZ77 compression."""
    if data[:4] == b'IMD5':
        data = data[0x20:]
    if data[:4] == b'LZ77':
        data = lz.decompress(data[4:])
    return data


# ---------------------------------------------------------------- Xbox 360 and Xbox

def package_picture(path):
    """The title's picture (PNG bytes) in an Xbox 360 content package's header (STFS: "LIVE",
    "PIRS" or "CON "). The header is plain: two picture sizes at 0x1712 (the package's own,
    the title's) and room for 0x4000 bytes of PNG each at 0x171A and 0x571A. A disc's nxeart
    (the dashboard's artwork for the game) has the title's picture in both."""
    with open(path, 'rb') as fp:
        d = fp.read(0x971A)
    if d[:4] not in (b'LIVE', b'PIRS', b'CON ') or len(d) < 0x971A:
        raise IconError(f'{os.path.basename(path)} is not a content package')
    own, title = struct.unpack_from('>II', d, 0x1712)
    for size, at in ((title, 0x571A), (own, 0x171A)):
        if 8 <= size <= 0x4000 and d[at:at + 8] == b'\x89PNG\r\n\x1a\n':
            return d[at:at + size]
    raise IconError(f'{os.path.basename(path)} has no picture in its header')


def xbox360_picture(install, listing=False):
    """The title picture (PNG bytes) of an installed Xbox 360 game: from its nxeart package,
    else from a default.xex that isn't encrypted."""
    name = next((n for n in sorted(os.listdir(install)) if n.lower() == 'nxeart'), None)
    why = 'the disc has no nxeart'
    if name:
        try:
            data = package_picture(os.path.join(install, name))
            if listing:
                print('Xbox 360 title picture (nxeart)')
            return data
        except IconError as e:
            why = str(e)
    try:
        data = xdbf_image(xex_resource(os.path.join(install, 'default.xex')))
    except IconError as e:
        raise IconError(f'{why}; {e}')
    if listing:
        print('Xbox 360 title picture (default.xex, title data)')
    return data


def xex_resource(path, name=None):
    """A resource of an Xbox 360 executable (default.xex): the one named name, by default the
    title's own (named after its title ID: its XDBF, with the title picture). Read as stored,
    "basic" (blocks with zero runs) or "normal" (LZX) compressed; an encrypted executable is
    not read."""
    with open(path, 'rb') as fp:
        d = fp.read()
    magic, _, data_off, _, sec_off, count = struct.unpack_from('>4sIIIII', d, 0)
    if magic != b'XEX2':
        raise IconError('not an XEX2 executable')
    opt = {k: v for k, v in (struct.unpack_from('>II', d, 0x18 + 8 * i) for i in range(count))}
    if name is None:
        name = f'{struct.unpack_from(">I", d, opt[0x00040006] + 12)[0]:08X}'   # execution info: title ID
    res = opt.get(0x000002FF)
    if res is None:
        raise IconError('the executable has no resources')
    for k in range((struct.unpack_from('>I', d, res)[0] - 4) // 16):
        rname, addr, size = struct.unpack_from('>8sII', d, res + 4 + 16 * k)
        if rname.rstrip(b'\0').decode('ascii', 'replace') == name:
            break
    else:
        raise IconError(f'the executable has no resource {name}')
    base = struct.unpack_from('>I', d, sec_off + 0x110)[0]   # security info: load address
    fmt = opt[0x000003FF]
    info_size, enc, comp = struct.unpack_from('>IHH', d, fmt)
    if enc:
        raise IconError('the executable is encrypted')
    want0, want1 = addr - base, addr - base + size
    if comp == 0:
        blocks = [(len(d) - data_off, 0)]
    elif comp == 1:   # basic: (stored bytes, zero bytes) runs
        blocks = [struct.unpack_from('>II', d, fmt + 8 + 8 * i) for i in range((info_size - 8) // 8)]
    elif comp == 2:   # normal: LZX
        return _xex_lzx(d, data_off, fmt, struct.unpack_from('>I', d, sec_off + 4)[0], want0, want1)
    else:
        raise IconError(f'the executable uses compression type {comp} (a delta patch?), not read')
    out, img, stream = bytearray(), 0, 0   # image position, position in the stored data
    for stored, zeros in blocks:
        lo, hi = max(want0, img), min(want1, img + stored)
        if lo < hi:
            out += d[data_off + stream + lo - img:data_off + stream + hi - img]
        img += stored
        stream += stored
        lo, hi = max(want0, img), min(want1, img + zeros)
        if lo < hi:
            out += bytes(hi - lo)
        img += zeros
    return bytes(out)


def _xex_lzx(d, data_off, fmt, image_size, want0, want1):
    """Image bytes want0..want1 of a "normally" (LZX) compressed XEX. The stored data is
    a chain of blocks: each starts with the next block's size and a SHA-1 of it, then chunks
    (16-bit big-endian size, bytes) up to a zero size; the chunks together are one LZX stream
    of the whole image."""
    import lzx
    window, size = struct.unpack_from('>II', d, fmt + 8)   # LZX window, first block's size
    raw = d[data_off:]
    stream, p = bytearray(), 0
    while size:
        if p + 24 > len(raw):
            raise IconError('the compressed executable is cut short')
        nxt = struct.unpack_from('>I', raw, p)[0]
        q = p + 24                                   # past the next size and the SHA-1
        while q + 2 <= p + size:
            n = raw[q] << 8 | raw[q + 1]
            q += 2
            if not n:
                break
            stream += raw[q:q + n]
            q += n
        p += size
        size = nxt
    try:
        image = lzx.decompress(bytes(stream), window.bit_length() - 1, image_size, limit=want1)
    except lzx.LzxError as e:
        raise IconError(f'the executable\'s compressed image: {e}')
    if len(image) < want1:
        raise IconError('the resource is past the end of the image')
    return image[want0:want1]


def xdbf_image(data, image_id=0x8000):
    """An image (PNG bytes) of an XDBF database: the title picture by default."""
    if data[:4] != b'XDBF':
        raise IconError('the title data is not an XDBF database')
    _, entry_cap, entry_count, free_cap, _ = struct.unpack_from('>IIIII', data, 4)
    start = 24 + 18 * entry_cap + 8 * free_cap
    images = []
    for i in range(entry_count):
        section, eid, off, size = struct.unpack_from('>HQII', data, 24 + 18 * i)
        if section == 2:   # images
            images.append((eid != image_id, data[start + off:start + off + size]))
    if not images:
        raise IconError('the title data has no picture')
    return min(images)[1]


def png_rows(data):
    """RGBA rows of an 8-bit, non-interlaced PNG (RGB, RGBA, grey, grey+alpha or palette)."""
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise IconError('not a PNG')
    pos, idat, plte, trns = 8, b'', None, None
    while pos < len(data):
        n, kind = struct.unpack_from('>I4s', data, pos)
        body = data[pos + 8:pos + 8 + n]
        if kind == b'IHDR':
            w, h, depth, ctype, _, _, interlace = struct.unpack('>IIBBBBB', body)
        elif kind == b'PLTE':
            plte = body
        elif kind == b'tRNS':
            trns = body
        elif kind == b'IDAT':
            idat += body
        pos += 12 + n
    if depth != 8 or interlace:
        raise IconError('PNG with an unusual bit depth or interlacing')
    ch = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]
    raw, stride = zlib.decompress(idat), w * ch
    rows, prev = [], bytearray(stride)
    for y in range(h):
        f, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):   # undo the row filter
            a = line[i - ch] if i >= ch else 0
            b, c = prev[i], prev[i - ch] if i >= ch else 0
            if f == 1:
                line[i] = (line[i] + a) & 0xFF
            elif f == 2:
                line[i] = (line[i] + b) & 0xFF
            elif f == 3:
                line[i] = (line[i] + (a + b) // 2) & 0xFF
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 0xFF
        prev = line
        if ctype == 6:
            rows.append([tuple(line[4 * x:4 * x + 4]) for x in range(w)])
        elif ctype == 2:
            rows.append([tuple(line[3 * x:3 * x + 3]) + (255,) for x in range(w)])
        elif ctype == 0:
            rows.append([(v, v, v, 255) for v in line])
        elif ctype == 4:
            rows.append([(line[2 * x],) * 3 + (line[2 * x + 1],) for x in range(w)])
        else:
            rows.append([tuple(plte[3 * v:3 * v + 3]) + ((trns[v] if trns and v < len(trns) else 255),)
                         for v in line])
    return w, h, rows


def _dxt_colours(c0, c1, four):
    p0, p1 = _rgb565(c0), _rgb565(c1)
    if four:
        return [p0, p1, tuple((2 * a + b) // 3 for a, b in zip(p0, p1)), tuple((a + 2 * b) // 3 for a, b in zip(p0, p1))]
    return [p0, p1, tuple((a + b) // 2 for a, b in zip(p0, p1)), (0, 0, 0, 0)]


def xbe_picture(path):
    """(width, height, RGBA rows) of an Xbox executable's title picture: its $$XTIMAGE section,
    an XPR0 texture (usually DXT1)."""
    with open(path, 'rb') as fp:
        d = fp.read()
    if d[:4] != b'XBEH':
        raise IconError('not an Xbox executable (XBE)')
    base, count, sections = struct.unpack_from('<I', d, 0x104)[0], *struct.unpack_from('<II', d, 0x11C)
    for i in range(count):
        _, _, _, raw, raw_size, name_addr = struct.unpack_from('<6I', d, sections - base + 0x38 * i)
        name = d[name_addr - base:d.index(b'\0', name_addr - base)]
        if name == b'$$XTIMAGE':
            xpr = d[raw:raw + raw_size]
            break
    else:
        raise IconError('the executable has no title picture ($$XTIMAGE)')
    if xpr[:4] != b'XPR0':
        raise IconError('the title picture is not an XPR0 texture')
    header_size = struct.unpack_from('<I', xpr, 8)[0]
    fmt = struct.unpack_from('<I', xpr, 12 + 12)[0]   # the texture's format word
    kind, w, h = (fmt >> 8) & 0xFF, 1 << ((fmt >> 20) & 15), 1 << ((fmt >> 24) & 15)
    px, k = xpr[header_size:], 0
    rows = [[(0, 0, 0, 0)] * w for _ in range(h)]
    if kind in (0x0C, 0x0E, 0x0F):   # DXT1 / DXT3 / DXT5, 4x4 blocks in rows
        for by in range(0, h, 4):
            for bx in range(0, w, 4):
                alpha = None
                if kind == 0x0E:   # 4 bits of alpha a pixel
                    alpha = [((px[k + i // 2] >> (4 * (i & 1))) & 15) * 17 for i in range(16)]
                    k += 8
                elif kind == 0x0F:   # two alphas and 3-bit indices
                    a0, a1 = px[k], px[k + 1]
                    bits = int.from_bytes(px[k + 2:k + 8], 'little')
                    pal = [a0, a1] + ([((6 - j) * a0 + (j + 1) * a1) // 7 for j in range(6)] if a0 > a1 else
                                      [((4 - j) * a0 + (j + 1) * a1) // 5 for j in range(4)] + [0, 255])
                    alpha = [pal[(bits >> (3 * i)) & 7] for i in range(16)]
                    k += 8
                c0, c1, bits = struct.unpack_from('<HHI', px, k)
                k += 8
                cols = _dxt_colours(c0, c1, c0 > c1 or alpha is not None)
                for i in range(16):
                    c = cols[(bits >> (2 * i)) & 3]
                    rows[by + i // 4][bx + i % 4] = c[:3] + ((alpha[i],) if alpha else (c[3],))
    elif kind in (0x06, 0x07):   # A8R8G8B8 / X8R8G8B8, swizzled (Morton order)
        for i in range(w * h):
            x = y = 0
            for bit in range(16):   # de-interleave the index into x and y
                if i >> (2 * bit) & 1:
                    x |= 1 << bit
                if i >> (2 * bit + 1) & 1:
                    y |= 1 << bit
            b, g, r, a = px[4 * i:4 * i + 4]
            if x < w and y < h:
                rows[y][x] = (r, g, b, a if kind == 0x06 else 255)
    else:
        raise IconError(f'title picture format {kind:#x} is not read')
    return w, h, rows


# ---------------------------------------------------------------- the picture

def game_picture(install, listing=False):
    """(width, height, RGBA rows) of the game's own picture."""
    path = os.path.join(install, 'files', 'opening.bnr')
    if not os.path.exists(path):
        # an Xbox 360 or Xbox game: its title picture
        if os.path.exists(os.path.join(install, 'default.xex')):
            return png_rows(xbox360_picture(install, listing))
        if os.path.exists(os.path.join(install, 'default.xbe')):
            if listing:
                print('Xbox title picture (default.xbe, $$XTIMAGE)')
            return xbe_picture(os.path.join(install, 'default.xbe'))
        raise IconError(f'{path} not found, nor default.xex / default.xbe')
    with open(path, 'rb') as fp:
        bnr = fp.read()
    if bnr[:4] in (b'BNR1', b'BNR2'):
        if listing:
            print('GameCube banner: 96x32 RGB5A3')
        return 96, 32, decode_texture(5, 96, 32, bnr[0x20:0x20 + 96 * 32 * 2])
    if bnr[0x40:0x44] != b'IMET':
        raise IconError('opening.bnr is neither a GameCube nor a Wii banner')
    icon = u8_files(unwrap(u8_files(bnr[0x600:])['meta/icon.bin']))
    # the release's region (game ID's 4th character): a Japanese release's logo is named _J
    with open(os.path.join(install, 'sys', 'boot.bin'), 'rb') as fp:
        japan = fp.read(4)[3:4] == b'J'
    best, best_score = None, -1
    for name, data in sorted(icon.items()):
        low = os.path.basename(name).lower()
        if not low.endswith('.tpl'):
            continue
        for w, h, rows in tpl_images(data):
            # the game's logo (the icon's pictures are named for what they are: "logo", not
            # its shadow, the release's language), else the most colourful picture
            colours = {p[:3] for r in rows for p in r if p[3] > 128}
            logo = 'logo' in low and 'sdw' not in low and 'shadow' not in low
            region_ok = ('_j' in low[:-4] or low[:-4].endswith('j')) == japan if logo else True
            score = (logo * 2 + region_ok) * 10**9 + len(colours) * min(w * h, 128 * 96)
            if listing:
                print(f'{name}: {w}x{h}, {len(colours)} colours' + (' (logo)' if logo else ''))
            if score > best_score:
                best, best_score = (w, h, rows), score
    if not best:
        raise IconError('the Wii icon has no pictures')
    return best


def bands(w, h, rows):
    """The pieces of a texture that holds several pictures above each other (an atlas):
    runs of rows with something visible, split at fully transparent rows."""
    out, start = [], None
    for y in range(h + 1):
        visible = y < h and any(p[3] > 8 for p in rows[y])
        if visible and start is None:
            start = y
        elif not visible and start is not None:
            out.append(crop(w, y - start, rows[start:y]))
            start = None
    return out


def _region(install):
    """The release's region: the game ID's 4th character ('' when the install has no boot.bin)."""
    path = os.path.join(install, 'sys', 'boot.bin')
    if not os.path.exists(path):
        return ''
    with open(path, 'rb') as fp:
        return fp.read(4)[3:4].decode('ascii', 'replace')


def recipe_picture(install, parts):
    """The picture a recipe's "icon" names, a list of parts stacked top to bottom, centred:
      {"texture": "<name>.tpl"}  a picture of a Wii channel icon; "band": n picks the nth of
                                 several pictures above each other in it
      {}                         the game's own picture (game_picture: GameCube banner, Xbox
                                 title picture, ...)
    and on either: "crop": [x, y, width, height] (a piece of it, e.g. a square of the 96x32
    GameCube banner), "regions": "EP" (only for releases whose game ID's 4th character is
    listed). For icons whose automatic pick (game_picture) is wrong or too wide."""
    region = _region(install)
    by_name = None
    pieces = []
    for part in parts:
        if part.get('regions') and region not in part['regions']:
            continue
        if 'texture' in part:
            if by_name is None:   # the Wii channel icon's textures, read once
                with open(os.path.join(install, 'files', 'opening.bnr'), 'rb') as fp:
                    bnr = fp.read()
                icon = u8_files(unwrap(u8_files(bnr[0x600:])['meta/icon.bin']))
                by_name = {os.path.basename(n).lower(): d for n, d in icon.items()}
            data = by_name.get(part['texture'].lower())
            if data is None:
                raise IconError(f'the icon has no {part["texture"]}')
            w, h, rows = tpl_images(data)[0]
        else:
            w, h, rows = game_picture(install)
        if 'band' in part:
            found = bands(w, h, rows)
            if part['band'] >= len(found):
                raise IconError(f'{part.get("texture", "the picture")} has {len(found)} pictures, '
                                f'not {part["band"] + 1}')
            w, h, rows = found[part['band']]
        if 'crop' in part:
            x, y, cw, ch = part['crop']
            if x < 0 or y < 0 or cw <= 0 or ch <= 0 or x + cw > w or y + ch > h:
                raise IconError(f'crop {part["crop"]} is outside the {w}x{h} picture')
            w, h, rows = cw, ch, [r[x:x + cw] for r in rows[y:y + ch]]
        pieces.append(crop(w, h, rows))
    if not pieces:
        raise IconError('the recipe names no picture for this release')
    width, gap = max(p[0] for p in pieces), 2
    height = sum(p[1] for p in pieces) + gap * (len(pieces) - 1)
    out, y = [[(0, 0, 0, 0)] * width for _ in range(height)], 0
    for w, h, rows in pieces:
        x = (width - w) // 2
        for k in range(h):
            out[y + k][x:x + w] = rows[k]
        y += h + gap
    return width, height, out


def placeholder(size=128):
    """(size, size, RGBA rows) of a plain grey disc, for a game without a picture that can be
    read. Drawn here: it comes from no game and no console."""
    c, rows = (size - 1) / 2, []
    for y in range(size):
        row = []
        for x in range(size):
            r = ((x - c) ** 2 + (y - c) ** 2) ** 0.5 / (size / 2)   # 0 centre .. 1 edge
            grey = 96 if 0.30 < r < 0.36 or r > 0.94 else 168       # hub ring and rim
            row.append((grey, grey, grey, 255) if 0.12 < r < 1 else (0, 0, 0, 0))
        rows.append(row)
    return size, size, rows


def crop(w, h, rows):
    """Without the fully transparent border."""
    ys = [y for y in range(h) if any(p[3] for p in rows[y])]
    xs = [x for x in range(w) if any(rows[y][x][3] for y in range(h))]
    if not ys or not xs:
        return w, h, rows
    y0, y1, x0, x1 = ys[0], ys[-1] + 1, xs[0], xs[-1] + 1
    return x1 - x0, y1 - y0, [r[x0:x1] for r in rows[y0:y1]]


def square(w, h, rows, size):
    """The picture scaled to fit size x size (an area average when smaller, so it stays
    smooth), centred with transparent sides."""
    scale = min(size / w, size / h)
    nw, nh = max(1, round(w * scale)), max(1, round(h * scale))
    ox, oy = (size - nw) // 2, (size - nh) // 2
    out = [[(0, 0, 0, 0)] * size for _ in range(size)]
    for y in range(nh):
        sy0, sy1 = y / scale, (y + 1) / scale
        for x in range(nw):
            sx0, sx1 = x / scale, (x + 1) / scale
            acc, total = [0.0, 0.0, 0.0, 0.0], 0.0
            for sy in range(int(sy0), min(h, int(sy1 - 1e-9) + 1)):
                fy = min(sy + 1, sy1) - max(sy, sy0)
                for sx in range(int(sx0), min(w, int(sx1 - 1e-9) + 1)):
                    f = fy * (min(sx + 1, sx1) - max(sx, sx0))
                    r, g, b, a = rows[sy][sx]
                    acc[0] += r * a * f   # colours weighted by alpha: no dark fringes
                    acc[1] += g * a * f
                    acc[2] += b * a * f
                    acc[3] += a * f
                    total += f
            a = acc[3] / total if total else 0
            out[oy + y][ox + x] = tuple(round(c / acc[3]) if acc[3] else 0 for c in acc[:3]) + (round(a),)
    return out


# ---------------------------------------------------------------- files

def png(rows):
    """A PNG (RGBA, 8 bits) of the rows."""
    h, w = len(rows), len(rows[0])
    raw = b''.join(b'\0' + bytes(c for p in r for c in p) for r in rows)

    def chunk(kind, body):
        return struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body) & 0xFFFFFFFF)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def ico(images):
    """An .ico of PNG images [(size, png bytes)] (Windows Vista and later read PNG icons)."""
    head = struct.pack('<HHH', 0, 1, len(images))
    offset = 6 + 16 * len(images)
    entries, body = b'', b''
    for size, data in images:
        entries += struct.pack('<BBBBHHII', size % 256, size % 256, 0, 0, 1, 32, len(data), offset + len(body))
        body += data
    return head + entries + body


def write_icon(install, out_dir, parts=None):
    """Writes icon.ico and icon.png; parts: the recipe's "icon" (recipe_picture), or None."""
    return write_picture(recipe_picture(install, parts) if parts else game_picture(install), out_dir)


def write_picture(picture, out_dir):
    """icon.ico and icon.png of a (width, height, RGBA rows)."""
    w, h, rows = crop(*picture)
    os.makedirs(out_dir, exist_ok=True)
    pngs = [(s, png(square(w, h, rows, s))) for s in SIZES]
    for name, data in (('icon.ico', ico(pngs)), ('icon.png', pngs[0][1])):
        path = os.path.join(out_dir, name)
        if os.path.exists(path):
            with open(path, 'rb') as fp:
                if fp.read() == data:
                    continue   # unchanged: the exe isn't rebuilt for it
        with open(path, 'wb') as fp:
            fp.write(data)
    return w, h


def main(argv):
    if len(argv) < 2 or '-h' in argv or '--help' in argv:
        print(__doc__)
        return 0
    try:
        if argv[1] == '--list':
            game_picture(argv[0], listing=True)
            return 0
        parts = json.loads(argv[argv.index('--parts') + 1]) if '--parts' in argv else None
        w, h = write_icon(argv[0], argv[1], parts)
    except (IconError, KeyError, struct.error, ValueError) as e:
        if '--or-placeholder' in argv:
            write_picture(placeholder(), argv[1])
            print(f'no picture from the game ({e}): a plain one -> {os.path.join(argv[1], "icon.ico")}')
            return 0
        print(f'{argv[0]}: no icon: {e}', file=sys.stderr)
        return 1
    print(f'icon from the game\'s {w}x{h} picture -> {os.path.join(argv[1], "icon.ico")}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
