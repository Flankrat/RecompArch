/* SPDX-License-Identifier: GPL-3.0-or-later */
/* CRC-32 (the one of zlib and ZIP), a byte at a time: recompiled functions carry their bytes'. */
#ifndef RECOMPARCH_SEGA_CRC_H
#define RECOMPARCH_SEGA_CRC_H

#include <stdint.h>

#define SEGA_CRC_START 0xFFFFFFFFu
static inline uint32_t sega_crc_byte(uint32_t crc, uint32_t v)
{
    static const uint32_t t[16] = {0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4,
                                   0x4DB26158, 0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
                                   0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C};
    crc ^= v;
    crc = crc >> 4 ^ t[crc & 15];
    return crc >> 4 ^ t[crc & 15];
}
static inline uint32_t sega_crc_end(uint32_t crc) { return ~crc; }

#endif
