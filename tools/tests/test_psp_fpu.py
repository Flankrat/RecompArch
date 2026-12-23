# SPDX-License-Identifier: GPL-3.0-or-later
"""The PSP's float unit (runtime/psp/fpu_ops.h) against exact arithmetic with fractions.

test_psp_vfpu.py already compares it with PPSSPP, but only in the state PPSSPP's interpreter gets
right on every PC. Here every rounding mode runs with and without the flush bit, and the expected
bits are worked out from the exact result, by the rules in fpu_ops.h.
"""
import math
import random
import struct
import unittest
from fractions import Fraction

from test_psp_vfpu import CXX, run_cxx

NAN, INF, SIGN, LARGEST = 0x7FC00000, 0x7F800000, 0x80000000, 0x7F7FFFFF
FLUSH = 0x01000000
SPECIAL = (0, SIGN, 1, SIGN | 1, 0x007FFFFF, 0x00800000, 0x00800001, 0x80800000, 0x3F800000, 0xBF800000, 0x3F7FFFFF, 0x3F800001,
           LARGEST, SIGN | LARGEST, INF, SIGN | INF, 0x7F800001, 0xFFC01234, 0x4B000000, 0x4B800001, 0x3F000000, 0x40200000,
           0xBF000000, 0x4F000000, 0xCF000000, 0x4EFFFFFF)


def is_nan(u):
    return u & 0x7FFFFFFF > INF


def value(u):
    return Fraction(struct.unpack('<f', struct.pack('<I', u))[0])


def turned(whole, rest, negative, mode):
    """A size cut to `whole` with `rest` (0 to 1) left over: does it go one up?"""
    if mode == 0:
        return whole + (rest > Fraction(1, 2) or (rest == Fraction(1, 2) and whole & 1))
    return whole + (rest > 0 and mode == (3 if negative else 2))


def to_float(exact, mode, zero=0):
    """The bits of an exact number, `zero` for nothing at all."""
    if exact == 0:
        return zero
    how, sign, size = mode & 3, SIGN if exact < 0 else 0, abs(exact)
    if mode & FLUSH and size < Fraction(1, 2 ** 126):
        return sign
    power = max(size.numerator.bit_length() - size.denominator.bit_length() - 1, -126)
    while size >= Fraction(2) ** (power + 1):
        power += 1
    scaled = size / Fraction(2) ** (power - 23)
    whole = turned(math.floor(scaled), scaled - math.floor(scaled), sign, how)
    bits = ((power + 126) << 23) + whole        # (a carry goes into the exponent by itself; a small one has no top bit)
    if bits >= INF:
        bits = INF if how == 0 or how == (3 if sign else 2) else LARGEST
    return sign | bits


def nan_of(a, b=0):
    return (a if is_nan(a) else b) | 0x00400000 if is_nan(a) or is_nan(b) else NAN


def want_add(a, b, mode):
    if is_nan(a) or is_nan(b):
        return nan_of(a, b)
    a_inf, b_inf = a & ~SIGN == INF, b & ~SIGN == INF
    if a_inf or b_inf:
        return NAN if a_inf and b_inf and a != b else a if a_inf else b
    if (a & ~SIGN == 0) != (b & ~SIGN == 0):
        return b if a & ~SIGN == 0 else a
    zero = a if a >> 31 == b >> 31 else SIGN if mode & 3 == 3 else 0
    return to_float(value(a) + value(b), mode, zero & SIGN)


def want_sub(a, b, mode):
    return nan_of(a, b) if is_nan(a) or is_nan(b) else want_add(a, b ^ SIGN, mode)


def want_mul(a, b, mode):
    if is_nan(a) or is_nan(b):
        return nan_of(a, b)
    sign = (a ^ b) & SIGN
    if INF in (a & ~SIGN, b & ~SIGN):
        return NAN if 0 in (a & ~SIGN, b & ~SIGN) else sign | INF
    return to_float(value(a) * value(b), mode, sign)


def want_div(a, b, mode):
    if is_nan(a) or is_nan(b):
        return nan_of(a, b)
    sign, a_size, b_size = (a ^ b) & SIGN, a & ~SIGN, b & ~SIGN
    if a_size == b_size and a_size in (0, INF):
        return NAN
    if a_size == INF or b_size == 0:
        return sign | INF
    return sign if b_size == INF else to_float(value(a) / value(b), mode, sign)


def want_sqrt(a, _b, mode):
    if is_nan(a):
        return nan_of(a)
    if a & ~SIGN == 0 or a == INF:
        return a
    if a & SIGN:
        return NAN
    exact = value(a)
    # 40 digits more than a float has; the root is never half way between two floats, so only "exact or not" matters
    scale = 2 ** 200
    root = math.isqrt(exact.numerator * scale * scale // exact.denominator)
    more = Fraction(root * root, scale * scale) != exact
    return to_float(Fraction(2 * root + more, 2 * scale), mode)


def want_from_int(a, _b, mode):
    return to_float(Fraction(a - (1 << 32) if a & SIGN else a), mode)


def want_to_int(a, _b, mode):
    if is_nan(a):
        return 0x7FFFFFFF
    if a & ~SIGN == INF:
        return SIGN if a & SIGN else 0x7FFFFFFF
    size = abs(value(a))
    whole = turned(math.floor(size), size - math.floor(size), a & SIGN, mode & 3)
    return max(-1 << 31, min((1 << 31) - 1, -whole if a & SIGN else whole)) & 0xFFFFFFFF


CALLS = {'add': ('fp_add(a, b, mode)', want_add), 'sub': ('fp_sub(a, b, mode)', want_sub), 'mul': ('fp_mul(a, b, mode)', want_mul),
         'div': ('fp_div(a, b, &mode)', want_div), 'sqrt': ('fp_sqrt(a, mode)', want_sqrt), 'from_int': ('fp_from_int(a, mode)', want_from_int),
         'to_int': ('fp_to_int(a, mode)', want_to_int)}


def inputs(name, count, rng):
    yield from ((a, b) for a in SPECIAL for b in (SPECIAL if name in ('add', 'sub', 'mul', 'div') else (0,)))
    for i in range(count):
        a, b = rng.getrandbits(32), rng.getrandbits(32)
        if i % 4 == 1:          # close to each other: a sum that cancels, a quotient near one
            b = a ^ rng.getrandbits(3 + i % 23)
        elif i % 4 == 2:        # a result around the smallest normal number
            e = rng.randrange(1, 126)
            other = 127 - e + rng.randrange(-2, 3) if name == 'mul' else e + 126 + rng.randrange(-2, 3) if name == 'div' else rng.randrange(1, 4)
            a = a & 0x807FFFFF | (e if name in ('mul', 'div') else rng.randrange(1, 4)) << 23
            b = b & 0x807FFFFF | max(0, min(254, other)) << 23
        elif i % 4 == 3:        # sizes games use
            a, b = (x & 0x807FFFFF | rng.randrange(110, 160) << 23 for x in (a, b))
        yield a, b


@unittest.skipUnless(CXX, 'no C++ compiler')
class Exact(unittest.TestCase):
    def test_every_rounding_mode(self):
        rng, body, want = random.Random(11), [], []
        for name, (call, wanted) in CALLS.items():
            pairs = list(inputs(name, 1200, rng))
            body.append(f'static const uint32_t {name}[][2] = {{' + ', '.join(f'{{{a}u, {b}u}}' for a, b in pairs) + '};\n'
                        f'static void run_{name}() {{ for (auto& p : {name}) for (uint32_t m = 0; m < 8; m++) {{ const uint32_t a = p[0], b = p[1]; '
                        f'uint32_t mode = (m & 3) | (m & 4) << 22; (void)b; (void)mode; printf("%u\\n", {call}); }} }}')
            want += [(name, a, b, m, wanted(a, b, m & 3 | (m & 4) << 22)) for a, b in pairs for m in range(8)]
        got = run_cxx('#include <stdio.h>\n#include "psp/fpu_ops.h"\n' + '\n'.join(body)
                      + '\nint main() { ' + ' '.join(f'run_{n}();' for n in CALLS) + ' }\n')
        self.assertEqual(len(got), len(want))
        wrong = [f'{n} {a:08X} {b:08X} mode {m}: {int(g):08X}, not {w:08X}' for (n, a, b, m, w), g in zip(want, got) if int(g) != w]
        self.assertEqual(wrong[:20], [], f'{len(wrong)} of {len(want)}')

    def test_comparing(self):
        """c.<cond>.s: bit 0 not comparable, bit 1 equal, bit 2 less"""
        pairs = [(a, b) for a in SPECIAL for b in SPECIAL]
        want = []
        for a, b in pairs:
            facts = 1 if is_nan(a) or is_nan(b) else None
            if facts is None:
                x, y = ((-1 if u & SIGN else 1) * (u & ~SIGN) for u in (a, b))      # (sizes order like the bits)
                facts = 2 if x == y else 4 if x < y else 0
            want.append(''.join('1' if cond & facts else '0' for cond in range(16)))
        got = run_cxx('#include <stdio.h>\n#include "psp/fpu_ops.h"\nstatic const uint32_t all[][2] = {' + ', '.join(f'{{{a}u, {b}u}}' for a, b in pairs)
                      + '};\nint main() { for (auto& p : all) { for (uint32_t c = 0; c < 16; c++) putchar(fp_compare(c, p[0], p[1]) ? \'1\' : \'0\'); putchar(10); } }\n')
        self.assertEqual(got, want)


if __name__ == '__main__':
    unittest.main()
