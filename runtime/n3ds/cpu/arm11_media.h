// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the ARMv6 "media" instructions do: the additions of the 3DS's ARM11 over the DS's ARMv5TE
// that work on bytes and halfwords inside a register. Plain functions on values, so that the
// interpreter (arm11_execute.cpp) and compiled game code can use the very same ones. Written from
// the ARM Architecture Reference Manual's definitions.
//
// Two results sit beside the value: `q` is only ever set (never cleared) when something saturated
// or overflowed, `ge` is replaced by the four byte-lane bits SEL reads.
#include <cstdint>

namespace n3ds::media
{
inline int32_t SignedSaturate(int64_t value, int bits, uint8_t& q)
{
    const int64_t top = ((int64_t)1 << (bits - 1)) - 1, bottom = -top - 1;
    if (value > top) return q = 1, (int32_t)top;
    if (value < bottom) return q = 1, (int32_t)bottom;
    return (int32_t)value;
}
inline uint32_t UnsignedSaturate(int64_t value, int bits, uint8_t& q)
{
    const int64_t top = ((int64_t)1 << bits) - 1;
    if (value > top) return q = 1, (uint32_t)top;
    if (value < 0) return q = 1, 0u;
    return (uint32_t)value;
}

// ---- parallel add and subtract ----
// How a lane's exact result becomes its stored bits: wrapped (and GE set), saturated, or halved.
enum class Parallel : uint8_t
{
    Signed = 1, SignedSaturating = 2, SignedHalving = 3,
    Unsigned = 5, UnsignedSaturating = 6, UnsignedHalving = 7,   // (the numbers are the encoding's)
};
// Which lanes are added and which subtracted. AddSubX / SubAddX cross the halfwords of the second
// operand: AddSubX adds in the upper half and subtracts in the lower.
enum class Lanes : uint8_t
{
    Add16 = 0, AddSubX = 1, SubAddX = 2, Sub16 = 3, Add8 = 4, Sub8 = 7,   // (the encoding's)
};

inline uint32_t ParallelAddSub(Parallel how, Lanes lanes, uint32_t a, uint32_t b, uint8_t& ge)
{
    const bool isSigned = (uint8_t)how < 4;
    const bool bytes = lanes == Lanes::Add8 || lanes == Lanes::Sub8;
    const bool crossed = lanes == Lanes::AddSubX || lanes == Lanes::SubAddX;
    const int width = bytes ? 8 : 16, count = 32 / width;
    const uint32_t mask = bytes ? 0xFF : 0xFFFF;
    const auto lane = [&](uint32_t from, int i) -> int32_t {
        const uint32_t bits = from >> (i * width) & mask;
        if (!isSigned) return (int32_t)bits;
        return bytes ? (int32_t)(int8_t)bits : (int32_t)(int16_t)bits;
    };
    uint32_t result = 0;
    uint8_t newGe = 0, ignored = 0;
    for (int i = 0; i < count; i++)
    {
        const bool add = lanes == Lanes::Add16 || lanes == Lanes::Add8 || (lanes == Lanes::AddSubX && i == 1) ||
                         (lanes == Lanes::SubAddX && i == 0);
        const int32_t x = lane(a, i), y = lane(b, crossed ? 1 - i : i);
        int32_t exact = add ? x + y : x - y;
        switch (how)
        {
        case Parallel::Signed:
        case Parallel::Unsigned:
        {
            // GE: signed, "the exact result isn't negative"; unsigned, the add's carry out or the
            // subtract's "no borrow"
            const bool set = !isSigned && add ? exact > (int32_t)mask : exact >= 0;
            if (set) newGe |= (uint8_t)((bytes ? 1 : 3) << (i * width / 8));
            break;
        }
        case Parallel::SignedSaturating: exact = SignedSaturate(exact, width, ignored); break;
        case Parallel::UnsignedSaturating: exact = (int32_t)UnsignedSaturate(exact, width, ignored); break;
        case Parallel::SignedHalving:
        case Parallel::UnsignedHalving: exact >>= 1; break;
        }
        result |= ((uint32_t)exact & mask) << (i * width);
    }
    if (how == Parallel::Signed || how == Parallel::Unsigned) ge = newGe;
    return result;
}

// SEL: each byte from a where its GE bit is set, else from b
inline uint32_t Select(uint32_t a, uint32_t b, uint8_t ge)
{
    uint32_t result = 0;
    for (int i = 0; i < 4; i++) result |= ((ge >> i & 1) ? a : b) & (0xFFu << (i * 8));
    return result;
}

// ---- saturating a whole value (the shift is done by the caller) or both halfwords ----
inline uint32_t Ssat(uint32_t value, int bits, uint8_t& q) { return (uint32_t)SignedSaturate((int32_t)value, bits, q); }
inline uint32_t Usat(uint32_t value, int bits, uint8_t& q) { return UnsignedSaturate((int32_t)value, bits, q); }
inline uint32_t Ssat16(uint32_t value, int bits, uint8_t& q)
{
    const uint32_t low = (uint32_t)SignedSaturate((int16_t)value, bits, q) & 0xFFFF;
    return low | (uint32_t)SignedSaturate((int16_t)(value >> 16), bits, q) << 16;
}
inline uint32_t Usat16(uint32_t value, int bits, uint8_t& q)
{
    const uint32_t low = UnsignedSaturate((int16_t)value, bits, q);
    return low | UnsignedSaturate((int16_t)(value >> 16), bits, q) << 16;
}

// ---- widening and byte order ----
inline uint32_t RotateRight(uint32_t value, int by) { return by ? value >> by | value << (32 - by) : value; }
inline uint32_t Sxtb(uint32_t v) { return (uint32_t)(int32_t)(int8_t)v; }
inline uint32_t Sxth(uint32_t v) { return (uint32_t)(int32_t)(int16_t)v; }
inline uint32_t Sxtb16(uint32_t v) { return (Sxtb(v) & 0xFFFF) | Sxtb(v >> 16) << 16; }
inline uint32_t Uxtb16(uint32_t v) { return v & 0x00FF00FF; }
// adding the widened halfwords to another register's halfwords (SXTAB16, UXTAB16)
inline uint32_t AddHalves(uint32_t a, uint32_t b) { return ((a + b) & 0xFFFF) | ((a >> 16) + (b >> 16)) << 16; }
inline uint32_t Rev(uint32_t v) { return v >> 24 | (v >> 8 & 0xFF00) | (v << 8 & 0xFF0000) | v << 24; }
inline uint32_t Rev16(uint32_t v) { return (v >> 8 & 0x00FF00FF) | (v << 8 & 0xFF00FF00); }
inline uint32_t Revsh(uint32_t v) { return Sxth(Rev16(v)); }

// ---- multiplies ----
// The two halfword products of SMLAD and its relatives; `swap`: b's halfwords change places
inline int64_t Product(uint32_t a, uint32_t b, bool swap, bool subtract)
{
    if (swap) b = b >> 16 | b << 16;
    const int64_t low = (int64_t)(int16_t)a * (int16_t)b;
    const int64_t high = (int64_t)(int16_t)(a >> 16) * (int16_t)(b >> 16);
    return subtract ? low - high : low + high;
}
// SMLAD / SMLSD (accumulate = Ra) and SMUAD / SMUSD (accumulate = 0). Q: the exact sum of all
// three parts doesn't fit; an overflow that the accumulator takes back doesn't count.
inline uint32_t DualMultiply(uint32_t a, uint32_t b, uint32_t accumulate, bool swap, bool subtract, uint8_t& q)
{
    const int64_t sum = Product(a, b, swap, subtract) + (int32_t)accumulate;
    if (sum != (int32_t)sum) q = 1;
    return (uint32_t)sum;
}
// SMLALD / SMLSLD: into 64 bits, no flags
inline uint64_t DualMultiplyLong(uint32_t a, uint32_t b, uint64_t accumulate, bool swap, bool subtract)
{
    return accumulate + (uint64_t)Product(a, b, swap, subtract);
}
// SMMLA / SMMLS (SMMUL with accumulate 0): the top word of a 64-bit product
inline uint32_t TopMultiply(uint32_t a, uint32_t b, uint32_t accumulate, bool round, bool subtract)
{
    const uint64_t product = (uint64_t)((int64_t)(int32_t)a * (int32_t)b);
    uint64_t sum = (uint64_t)accumulate << 32;
    sum = subtract ? sum - product : sum + product;
    if (round) sum += 0x80000000u;
    return (uint32_t)(sum >> 32);
}
// UMAAL: a product plus two words always fits in 64 bits
inline uint64_t Umaal(uint32_t a, uint32_t b, uint32_t high, uint32_t low) { return (uint64_t)a * b + high + low; }
// USAD8: the sum of the four bytes' differences
inline uint32_t ByteDifferences(uint32_t a, uint32_t b)
{
    uint32_t sum = 0;
    for (int i = 0; i < 32; i += 8)
    {
        const uint32_t x = a >> i & 0xFF, y = b >> i & 0xFF;
        sum += x > y ? x - y : y - x;
    }
    return sum;
}
}   // namespace n3ds::media
