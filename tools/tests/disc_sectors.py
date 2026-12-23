# SPDX-License-Identifier: GPL-3.0-or-later
"""Complete CD sectors for made-up test discs: header, error detection and correction codes as ECMA-130 describes them.

  xa(sound, lba, channel)  2304 bytes of compressed sound -> 2352 (mode 2, form 2; file 1)
  mode2(user, lba)   2048 bytes -> 2352 (mode 2, form 1, what PlayStation programs are stored in)
"""

SYNC = b'\0' + b'\xff' * 10 + b'\0'

_EDC = []
for _n in range(256):
    for _ in range(8):
        _n = _n >> 1 ^ (0xD8018001 if _n & 1 else 0)
    _EDC.append(_n)


def edc(data):
    """The 32-bit check over a sector's data: x^32 + x^31 + x^16 + x^15 + x^4 + x^3 + x + 1, lowest bit first."""
    c = 0
    for b in data:
        c = c >> 8 ^ _EDC[(c ^ b) & 0xFF]
    return c.to_bytes(4, 'little')


# the field of 256 elements the correction codes work in: x^8 + x^4 + x^3 + x^2 + 1
_EXP, _LOG = [1] * 255, [0] * 256
for _n in range(1, 255):
    _EXP[_n] = _EXP[_n - 1] << 1 ^ (0x11D if _EXP[_n - 1] & 0x80 else 0)
for _n, _v in enumerate(_EXP):
    _LOG[_v] = _n


def _times(a, n):
    return _EXP[(_LOG[a] + n) % 255] if a else 0


def _two_checks(word):
    """The two bytes that make sum(v) = 0 and sum(v * 2^position) = 0 over the word and themselves,
    positions counted from the end."""
    s0 = s1 = 0
    for k, v in enumerate(word):
        s0 ^= v
        s1 ^= _times(v, len(word) + 1 - k)
    # a + b = s0 and 2a + b = s1, so 3a = s0 + s1
    s = s0 ^ s1
    a = _EXP[(_LOG[s] - _LOG[3]) % 255] if s else 0
    return a, a ^ s0


def _correction(block):
    """P and Q for 2064 bytes (header to the end of the data): even and odd bytes separately."""
    data = bytearray(block) + bytearray(276)
    for odd in (0, 1):
        for column in range(43):
            a, b = _two_checks([data[2 * (43 * row + column) + odd] for row in range(24)])
            data[2 * (43 * 24 + column) + odd], data[2 * (43 * 25 + column) + odd] = a, b
        for diagonal in range(26):
            a, b = _two_checks([data[2 * ((44 * k + 43 * diagonal) % 1118) + odd] for k in range(43)])
            data[2 * (1118 + diagonal) + odd], data[2 * (1144 + diagonal) + odd] = a, b
    return bytes(data[2064:])


def _bcd(v):
    return v // 10 << 4 | v % 10


def _header(lba):
    at = lba + 150
    return bytes([_bcd(at // 4500), _bcd(at // 75 % 60), _bcd(at % 75), 2])


def xa(sound, lba, channel):
    sub = bytes([1, channel, 0x64, 1]) * 2      # real time, form 2, sound; stereo, 37800 a second, 4 bits
    body = sub + sound.ljust(2324, b'\0')
    return SYNC + _header(lba) + body + edc(body)


def mode2(user, lba):
    header = _header(lba)
    sub = bytes([0, 0, 8, 0]) * 2               # form 1, data
    body = sub + user.ljust(2048, b'\0')
    body += edc(body)
    return SYNC + header + body + _correction(bytes(4) + body)   # (the header counts as zeros in this mode)
