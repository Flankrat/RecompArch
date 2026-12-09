// SPDX-License-Identifier: GPL-2.0-or-later
// RecompArch: the two hashes Dolphin's DSP code uses (Common/Hash.cpp): Adler-32, for the DSP
// ROMs' known-good list (DSPCore.cpp VerifyRoms), and Ector's CRC, which names a microcode by
// its instruction RAM (the same hash our high-level AX/Zelda code picks a microcode by).
#pragma once
#include "CommonTypes.h"

namespace Common
{
inline u32 HashAdler32(const u8* data, size_t len)
{
    // as Dolphin's: the two sums modulo 65521, at most 5552 bytes between reductions
    u32 a = 1, b = 0;
    while (len)
    {
        size_t tlen = len > 5552 ? 5552 : len;
        len -= tlen;
        do
        {
            a += *data++;
            b += a;
        } while (--tlen);
        a = (a & 0xffff) + (a >> 16) * (65536 - 65521);
        b = (b & 0xffff) + (b >> 16) * (65536 - 65521);
    }
    if (a >= 65521) a -= 65521;
    b = (b & 0xffff) + (b >> 16) * (65536 - 65521);
    if (b >= 65521) b -= 65521;
    return (b << 16) | a;
}

inline u32 HashEctor(const u8* ptr, size_t length)
{
    u32 crc = 0;
    for (size_t i = 0; i < length; i++)
    {
        crc ^= ptr[i];
        crc = (crc << 3) | (crc >> 29);
    }
    return crc;
}
}   // namespace Common
