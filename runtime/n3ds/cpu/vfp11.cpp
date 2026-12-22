// SPDX-License-Identifier: GPL-3.0-or-later
// VFPv2 arithmetic in integers (vfp11.h). Every operation has the same three steps: take the
// operands apart, work out the exact result (or enough bits of it plus "something was left over"),
// and round once at the end (RoundPack).
#include "vfp11.h"

namespace n3ds::vfp
{
namespace
{
using u128 = unsigned __int128;

template <class Bits> struct Format;
template <> struct Format<uint32_t>
{
    static constexpr int kPrecision = 24, kMaxExponent = 127;   // significant bits, largest exponent
};
template <> struct Format<uint64_t>
{
    static constexpr int kPrecision = 53, kMaxExponent = 1023;
};
template <class Bits> constexpr int kFraction = Format<Bits>::kPrecision - 1;      // stored fraction bits
template <class Bits> constexpr int kSignShift = (int)sizeof(Bits) * 8 - 1;
template <class Bits> constexpr Bits kFractionMask = ((Bits)1 << kFraction<Bits>) - 1;
template <class Bits> constexpr Bits kInfinity = (Bits)(2 * Format<Bits>::kMaxExponent + 1) << kFraction<Bits>;
template <class Bits> constexpr Bits kQuietBit = (Bits)1 << (kFraction<Bits> - 1);
template <class Bits> constexpr Bits kDefaultNanBits = kInfinity<Bits> | kQuietBit<Bits>;
template <class Bits> constexpr Bits SignBit(bool negative) { return (Bits)negative << kSignShift<Bits>; }

enum class Kind : uint8_t { Zero, Finite, Infinity, Nan };
// A value taken apart. Finite: significand * 2^exponent, with the significand's bit 63 set.
struct Number
{
    Kind kind = Kind::Zero;
    bool negative = false;
    int exponent = 0;
    uint64_t significand = 0;
};

template <class Bits> bool IsNan(Bits a) { return Abs(a) > kInfinity<Bits>; }
template <class Bits> bool IsSignalling(Bits a) { return IsNan(a) && !(a & kQuietBit<Bits>); }

template <class Bits> Number Unpack(Bits a, uint32_t& fpscr)
{
    Number n;
    n.negative = a >> kSignShift<Bits> & 1;
    const int biased = (int)((a & kInfinity<Bits>) >> kFraction<Bits>);
    uint64_t fraction = a & kFractionMask<Bits>;
    if (biased == 2 * Format<Bits>::kMaxExponent + 1)
    {
        n.kind = fraction ? Kind::Nan : Kind::Infinity;
        return n;
    }
    n.exponent = 1 - Format<Bits>::kMaxExponent - kFraction<Bits>;   // a denormal's (and exponent 1's) last bit
    if (biased != 0)
    {
        fraction |= (uint64_t)1 << kFraction<Bits>;
        n.exponent += biased - 1;
    }
    else if (fraction && (fpscr & kFlushToZero))
    {
        fpscr |= kInputDenormal;
        fraction = 0;
    }
    if (!fraction) return n;
    n.kind = Kind::Finite;
    const int shift = __builtin_clzll(fraction);
    n.significand = fraction << shift;
    n.exponent -= shift;
    return n;
}

// The one place that rounds: significand (bit 63 set) * 2^exponent, `sticky` if the exact value
// has more below the last bit.
template <class Bits> Bits RoundPack(bool negative, int exponent, uint64_t significand, bool sticky, uint32_t& fpscr)
{
    constexpr int kPrecision = Format<Bits>::kPrecision, kMax = Format<Bits>::kMaxExponent, kMin = 1 - kMax;
    const Bits sign = SignBit<Bits>(negative);
    int top = exponent + 63;            // the exponent of the leading bit
    const bool tiny = top < kMin;       // ARM decides this before rounding
    if (tiny && (fpscr & kFlushToZero))
    {
        fpscr |= kUnderflow;            // (and not inexact: that is how ARM marks a flushed result)
        return sign;
    }
    const int shift = 64 - kPrecision + (tiny ? kMin - top : 0);
    uint64_t kept = 0;
    bool half = false;                  // the first bit that is dropped; sticky: any below it
    if (shift > 64) sticky = true;
    else
    {
        half = significand >> (shift - 1) & 1;
        sticky |= (significand & (((uint64_t)1 << (shift - 1)) - 1)) != 0;
        kept = shift == 64 ? 0 : significand >> shift;
    }
    const bool inexact = half || sticky;
    bool up = false;
    switch (RoundingMode(fpscr))
    {
    case Round::Nearest: up = half && (sticky || (kept & 1)); break;
    case Round::Up: up = inexact && !negative; break;
    case Round::Down: up = inexact && negative; break;
    case Round::Zero: break;
    }
    kept += up;
    if (inexact) fpscr |= tiny ? kUnderflow | kInexact : kInexact;
    if (tiny) return sign | (Bits)kept;   // (rounded up to the smallest normal number: its bits are right too)
    if (kept >> kPrecision)
    {
        kept >>= 1;
        top++;
    }
    if (top > kMax)
    {
        fpscr |= kOverflow | kInexact;
        const Round mode = RoundingMode(fpscr);
        const bool toInfinity = mode == Round::Nearest || (mode == Round::Up && !negative) || (mode == Round::Down && negative);
        return sign | (toInfinity ? kInfinity<Bits> : kInfinity<Bits> - 1);   // infinity - 1: the largest finite value
    }
    return sign | (Bits)(top + kMax) << kFraction<Bits> | ((Bits)kept & kFractionMask<Bits>);
}

// The same for an exact result of up to 128 bits (not zero): value * 2^exponent
template <class Bits> Bits RoundPackWide(bool negative, int exponent, u128 value, bool sticky, uint32_t& fpscr)
{
    const uint64_t high = (uint64_t)(value >> 64);
    const int shift = high ? __builtin_clzll(high) : 64 + __builtin_clzll((uint64_t)value);
    value <<= shift;
    return RoundPack<Bits>(negative, exponent - shift + 64, (uint64_t)(value >> 64), sticky || (uint64_t)value != 0, fpscr);
}

template <class Bits> Bits Invalid(uint32_t& fpscr)
{
    fpscr |= kInvalid;
    return kDefaultNanBits<Bits>;
}
// The result when an operand is a NaN: a signalling one first, then the first quiet one
template <class Bits> Bits PropagateNan(Bits a, Bits b, uint32_t& fpscr)
{
    if (IsSignalling(a) || IsSignalling(b)) fpscr |= kInvalid;
    if (fpscr & kDefaultNan) return kDefaultNanBits<Bits>;
    if (IsSignalling(a)) return a | kQuietBit<Bits>;
    if (IsSignalling(b)) return b | kQuietBit<Bits>;
    return IsNan(a) ? a : b;
}

template <class Bits> Bits AddNumbers(const Number& x, const Number& y, uint32_t& fpscr)
{
    if (x.kind == Kind::Infinity || y.kind == Kind::Infinity)
    {
        if (x.kind == y.kind && x.negative != y.negative) return Invalid<Bits>(fpscr);
        return SignBit<Bits>(x.kind == Kind::Infinity ? x.negative : y.negative) | kInfinity<Bits>;
    }
    // zero as the result of x + -x (and of +0 + -0): negative only when rounding down
    const bool cancelled = RoundingMode(fpscr) == Round::Down;
    if (x.kind == Kind::Zero && y.kind == Kind::Zero) return SignBit<Bits>(x.negative == y.negative ? x.negative : cancelled);
    if (x.kind == Kind::Zero) return RoundPack<Bits>(y.negative, y.exponent, y.significand, false, fpscr);
    if (y.kind == Kind::Zero) return RoundPack<Bits>(x.negative, x.exponent, x.significand, false, fpscr);

    const bool swap = y.exponent > x.exponent || (y.exponent == x.exponent && y.significand > x.significand);
    const Number &big = swap ? y : x, &small = swap ? x : y;
    const int distance = big.exponent - small.exponent;
    // both with 63 spare bits below; what the small one loses there only matters as "something"
    const u128 a = (u128)big.significand << 63;
    u128 b = (u128)small.significand << 63;
    bool lost = false;
    if (distance >= 127)
    {
        b = 0;
        lost = true;
    }
    else if (distance > 0)
    {
        lost = (b & (((u128)1 << distance) - 1)) != 0;
        b >>= distance;
    }
    if (big.negative == small.negative) return RoundPackWide<Bits>(big.negative, big.exponent - 63, a + b, lost, fpscr);
    const u128 difference = a - b - (lost ? 1 : 0);   // a bit less than a - b was lost: one less, and sticky
    if (difference == 0 && !lost) return SignBit<Bits>(cancelled);
    return RoundPackWide<Bits>(big.negative, big.exponent - 63, difference, lost, fpscr);
}
}   // namespace

template <class Bits> Bits Add(Bits a, Bits b, uint32_t& fpscr)
{
    const Number x = Unpack(a, fpscr), y = Unpack(b, fpscr);
    if (x.kind == Kind::Nan || y.kind == Kind::Nan) return PropagateNan(a, b, fpscr);
    return AddNumbers<Bits>(x, y, fpscr);
}

template <class Bits> Bits Sub(Bits a, Bits b, uint32_t& fpscr)
{
    // not Add(a, Neg(b)): a NaN in b keeps its own sign
    const Number x = Unpack(a, fpscr);
    Number y = Unpack(b, fpscr);
    if (x.kind == Kind::Nan || y.kind == Kind::Nan) return PropagateNan(a, b, fpscr);
    y.negative = !y.negative;
    return AddNumbers<Bits>(x, y, fpscr);
}

template <class Bits> Bits Mul(Bits a, Bits b, uint32_t& fpscr)
{
    const Number x = Unpack(a, fpscr), y = Unpack(b, fpscr);
    if (x.kind == Kind::Nan || y.kind == Kind::Nan) return PropagateNan(a, b, fpscr);
    const bool negative = x.negative != y.negative;
    if (x.kind == Kind::Infinity || y.kind == Kind::Infinity)
    {
        if (x.kind == Kind::Zero || y.kind == Kind::Zero) return Invalid<Bits>(fpscr);
        return SignBit<Bits>(negative) | kInfinity<Bits>;
    }
    if (x.kind == Kind::Zero || y.kind == Kind::Zero) return SignBit<Bits>(negative);
    return RoundPackWide<Bits>(negative, x.exponent + y.exponent, (u128)x.significand * y.significand, false, fpscr);
}

template <class Bits> Bits Div(Bits a, Bits b, uint32_t& fpscr)
{
    const Number x = Unpack(a, fpscr), y = Unpack(b, fpscr);
    if (x.kind == Kind::Nan || y.kind == Kind::Nan) return PropagateNan(a, b, fpscr);
    const bool negative = x.negative != y.negative;
    if (x.kind == y.kind && x.kind != Kind::Finite) return Invalid<Bits>(fpscr);   // 0/0, infinity/infinity
    if (x.kind == Kind::Infinity) return SignBit<Bits>(negative) | kInfinity<Bits>;
    if (x.kind == Kind::Zero || y.kind == Kind::Infinity) return SignBit<Bits>(negative);
    if (y.kind == Kind::Zero)
    {
        fpscr |= kDivideByZero;
        return SignBit<Bits>(negative) | kInfinity<Bits>;
    }
    // long division, one bit at a time: 65 bits of quotient, the rest is "something left over"
    u128 rest = x.significand, quotient = 0;
    for (int i = 0; i < 65; i++)
    {
        quotient <<= 1;
        if (rest >= y.significand)
        {
            rest -= y.significand;
            quotient |= 1;
        }
        rest <<= 1;
    }
    return RoundPackWide<Bits>(negative, x.exponent - y.exponent - 64, quotient, rest != 0, fpscr);
}

template <class Bits> Bits Sqrt(Bits a, uint32_t& fpscr)
{
    const Number x = Unpack(a, fpscr);
    if (x.kind == Kind::Nan) return PropagateNan(a, a, fpscr);
    if (x.kind == Kind::Zero) return SignBit<Bits>(x.negative);
    if (x.negative) return Invalid<Bits>(fpscr);
    if (x.kind == Kind::Infinity) return a;
    // the root of value * 2^exponent with an even exponent is root(value) * 2^(exponent / 2)
    const int widen = (x.exponent - 62) % 2 == 0 ? 62 : 63;
    u128 rest = (u128)x.significand << widen;
    u128 root = 0;
    for (u128 bit = (u128)1 << 126; bit != 0; bit >>= 2)
    {
        if (rest >= root + bit)
        {
            rest -= root + bit;
            root = (root >> 1) + bit;
        }
        else root >>= 1;
    }
    return RoundPackWide<Bits>(false, (x.exponent - widen) / 2, root, rest != 0, fpscr);
}

template <class Bits> uint32_t Compare(Bits a, Bits b, bool withSignal, uint32_t& fpscr)
{
    constexpr uint32_t kLess = 0x80000000, kEqual = 0x60000000, kGreater = 0x20000000, kUnordered = 0x30000000;
    const Number x = Unpack(a, fpscr), y = Unpack(b, fpscr);
    if (x.kind == Kind::Nan || y.kind == Kind::Nan)
    {
        if (withSignal || IsSignalling(a) || IsSignalling(b)) fpscr |= kInvalid;
        return kUnordered;
    }
    // each as a whole number that sorts like the value (a flushed denormal counts as zero)
    const auto order = [](const Number& n, Bits bits) -> int64_t {
        const int64_t size = n.kind == Kind::Zero ? 0 : (int64_t)Abs(bits);
        return n.negative ? -size : size;
    };
    const int64_t p = order(x, a), q = order(y, b);
    return p == q ? kEqual : p < q ? kLess : kGreater;
}

template <class Bits> uint32_t ToInt(Bits a, bool isSigned, Round mode, uint32_t& fpscr)
{
    const Number x = Unpack(a, fpscr);
    const uint32_t highest = isSigned ? 0x7FFFFFFF : 0xFFFFFFFF, lowest = isSigned ? 0x80000000 : 0;
    if (x.kind == Kind::Nan)
    {
        fpscr |= kInvalid;
        return 0;
    }
    if (x.kind == Kind::Zero) return 0;
    if (x.kind == Kind::Infinity || x.exponent + 63 > 32)   // 2^33 and up: doesn't fit however it rounds
    {
        fpscr |= kInvalid;
        return x.negative ? lowest : highest;
    }
    const int shift = -x.exponent;   // 31 or more: the bits after the binary point
    uint64_t whole = 0;
    bool half = false, sticky = true;
    if (shift <= 64)
    {
        whole = shift == 64 ? 0 : x.significand >> shift;
        half = x.significand >> (shift - 1) & 1;
        sticky = (x.significand & (((uint64_t)1 << (shift - 1)) - 1)) != 0;
    }
    const bool inexact = half || sticky;
    if ((mode == Round::Nearest && half && (sticky || (whole & 1))) || (mode == Round::Up && inexact && !x.negative) ||
        (mode == Round::Down && inexact && x.negative))
        whole++;
    const uint64_t limit = x.negative ? (isSigned ? 0x80000000ull : 0) : highest;
    if (whole > limit)
    {
        fpscr |= kInvalid;   // (and not inexact)
        return x.negative ? lowest : highest;
    }
    if (inexact) fpscr |= kInexact;
    return x.negative ? 0u - (uint32_t)whole : (uint32_t)whole;
}

template <class Bits> Bits FromInt(uint32_t a, bool isSigned, uint32_t& fpscr)
{
    if (a == 0) return 0;
    const bool negative = isSigned && a >> 31;
    const uint64_t size = negative ? 0u - a : a;
    const int shift = __builtin_clzll(size);
    return RoundPack<Bits>(negative, -shift, size << shift, false, fpscr);
}

uint64_t SingleToDouble(uint32_t a, uint32_t& fpscr)
{
    const Number x = Unpack(a, fpscr);
    if (x.kind == Kind::Nan)
    {
        if (IsSignalling(a)) fpscr |= kInvalid;
        if (fpscr & kDefaultNan) return kDefaultNanBits<uint64_t>;
        return SignBit<uint64_t>(x.negative) | kDefaultNanBits<uint64_t> | (uint64_t)(a & kFractionMask<uint32_t>) << 29;
    }
    if (x.kind == Kind::Infinity) return SignBit<uint64_t>(x.negative) | kInfinity<uint64_t>;
    if (x.kind == Kind::Zero) return SignBit<uint64_t>(x.negative);
    return RoundPack<uint64_t>(x.negative, x.exponent, x.significand, false, fpscr);
}

uint32_t DoubleToSingle(uint64_t a, uint32_t& fpscr)
{
    const Number x = Unpack(a, fpscr);
    if (x.kind == Kind::Nan)
    {
        if (IsSignalling(a)) fpscr |= kInvalid;
        if (fpscr & kDefaultNan) return kDefaultNanBits<uint32_t>;
        return SignBit<uint32_t>(x.negative) | kDefaultNanBits<uint32_t> | (uint32_t)((a & kFractionMask<uint64_t>) >> 29);
    }
    if (x.kind == Kind::Infinity) return SignBit<uint32_t>(x.negative) | kInfinity<uint32_t>;
    if (x.kind == Kind::Zero) return SignBit<uint32_t>(x.negative);
    return RoundPack<uint32_t>(x.negative, x.exponent, x.significand, false, fpscr);
}

#define N3DS_VFP_FOR(Bits)                                  \
    template Bits Add(Bits, Bits, uint32_t&);               \
    template Bits Sub(Bits, Bits, uint32_t&);               \
    template Bits Mul(Bits, Bits, uint32_t&);               \
    template Bits Div(Bits, Bits, uint32_t&);               \
    template Bits Sqrt(Bits, uint32_t&);                    \
    template uint32_t Compare(Bits, Bits, bool, uint32_t&); \
    template uint32_t ToInt(Bits, bool, Round, uint32_t&);  \
    template Bits FromInt(uint32_t, bool, uint32_t&);
N3DS_VFP_FOR(uint32_t)
N3DS_VFP_FOR(uint64_t)
#undef N3DS_VFP_FOR
}   // namespace n3ds::vfp
