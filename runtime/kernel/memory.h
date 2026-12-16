// SPDX-License-Identifier: GPL-2.0-only
// Guest memory: the host address of every guest address, and big-endian accessors.
#pragma once
#include <cstdint>
#include <cstring>
#include "../platform/compat.h"   // (the byte-swap intrinsics on every platform)

// MEM1, the 24 MiB of main memory both consoles have
constexpr uint32_t MEM1_SIZE = 0x01800000;
// What is mapped for MEM1: 32 MiB, the next power of two, as Dolphin allocates it, and then
// again every 32 MiB up to 128 MiB (MEM1_MIRRORS): Dolphin masks a physical address below
// 0x08000000 with its RAM mask (32 MiB - 1), so 0x81800000-0x81FFFFFF is memory nothing else
// uses and 0x82000000-0x87FFFFFF are copies of MEM1 (the Wii's BAT maps 256 MiB there).
// Shaun White Skateboarding's protection code reads through 0x81800000 and on past
// 0x82000000 (RECOMPARCH-C); before, that was a host fault. Everything else (DMA bounds)
// keeps MEM1_SIZE.
constexpr uint32_t MEM1_MAP_SIZE = 0x02000000;
constexpr uint32_t MEM1_MIRRORS = 4;   // 0x?0000000-0x?7FFFFFF, at 0x00, 0x80 and 0xC0
// MEM2, the Wii's 64 MiB at physical 0x10000000
constexpr uint32_t MEM2_SIZE = 0x04000000;
// The locked (scratchpad) half of the data cache, where the CPU maps it
constexpr uint32_t LOCKED_CACHE_ADDR = 0xE0000000;
constexpr uint32_t LOCKED_CACHE_SIZE = 0x4000;
// Some GameCube games (Crash Nitro Kart, Batman: Rise of Sin Tzu) set up a page table and use
// virtual memory at 0x7E000000, paged in from ARAM by their own exception handler. Like
// Dolphin without MMU emulation ("fake VMEM"), these 32 MiB are plain RAM, always present,
// so the game never takes a page fault there.
constexpr uint32_t FAKE_VMEM_ADDR = 0x7E000000;
constexpr uint32_t FAKE_VMEM_SIZE = 0x02000000;

// Where guest address 0 lies in host memory. A single host reservation spans all 32 bits of
// guest addresses (the platform's Memory_Init makes it)
extern uint8_t* g_base;
bool Memory_Init();

// Host pointer of a guest address
inline uint8_t* GuestPtr(uint32_t addr) { return g_base + addr; }

// Reads: guest memory is big-endian, so wider values are byte-swapped on the host
inline uint8_t Read8(uint32_t addr) { return *GuestPtr(addr); }
inline uint16_t Read16(uint32_t addr)
{
    uint16_t v;
    memcpy(&v, GuestPtr(addr), sizeof v);
    return _byteswap_ushort(v);
}
inline uint32_t Read32(uint32_t addr)
{
    uint32_t v;
    memcpy(&v, GuestPtr(addr), sizeof v);
    return _byteswap_ulong(v);
}
inline uint64_t Read64(uint32_t addr)
{
    uint64_t v;
    memcpy(&v, GuestPtr(addr), sizeof v);
    return _byteswap_uint64(v);
}

// Writes, swapped back to big-endian
inline void Write8(uint32_t addr, uint8_t v) { *GuestPtr(addr) = v; }
inline void Write16(uint32_t addr, uint16_t v)
{
    v = _byteswap_ushort(v);
    memcpy(GuestPtr(addr), &v, sizeof v);
}
inline void Write32(uint32_t addr, uint32_t v)
{
    v = _byteswap_ulong(v);
    memcpy(GuestPtr(addr), &v, sizeof v);
}
inline void Write64(uint32_t addr, uint64_t v)
{
    v = _byteswap_uint64(v);
    memcpy(GuestPtr(addr), &v, sizeof v);
}


// Host pointer of a physical address, through the cached mirror at 0x80000000 (the top three
// bits, the mirror's own, are dropped first)
inline uint8_t* PhysPtr(uint32_t phys) { return GuestPtr(0x80000000u | (phys & 0x1FFFFFFFu)); }
// Whether a DMA range is all in RAM (MEM1, or the Wii's MEM2 at 0x10000000). Outside it
// nothing is mapped, so a DMA engine must not touch it (a host crash otherwise).
inline bool PhysRangeOk(uint32_t phys, uint32_t len)
{
    uint32_t p = phys & 0x1FFFFFFF;
    if (p < MEM1_SIZE) return len <= MEM1_SIZE - p;
    if (p >= 0x10000000 && p < 0x10000000 + MEM2_SIZE) return len <= 0x10000000 + MEM2_SIZE - p;
    return false;
}
