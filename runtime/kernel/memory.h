// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
#include <cstring>
#include "../platform/compat.h"

// Guest physical memory layout (Wii)
constexpr uint32_t MEM1_SIZE = 0x01800000;   // 24 MiB
// What is mapped for MEM1: 32 MiB, the next power of two, as Dolphin allocates it, and then
// again every 32 MiB up to 128 MiB (MEM1_MIRRORS): Dolphin masks a physical address below
// 0x08000000 with its RAM mask (32 MiB - 1), so 0x81800000-0x81FFFFFF is memory nothing else
// uses and 0x82000000-0x87FFFFFF are copies of MEM1 (the Wii's BAT maps 256 MiB there).
// Shaun White Skateboarding's protection code reads through 0x81800000 and on past
// 0x82000000 (RECOMPARCH-C); before, that was a host fault. Everything else (DMA bounds,
// address canonicalising) keeps MEM1_SIZE.
constexpr uint32_t MEM1_MAP_SIZE = 0x02000000;
constexpr uint32_t MEM1_MIRRORS = 4;   // 0x?0000000-0x?7FFFFFF, at 0x00, 0x80 and 0xC0
constexpr uint32_t MEM2_SIZE = 0x04000000;   // 64 MiB
constexpr uint32_t LOCKED_CACHE_ADDR = 0xE0000000;
constexpr uint32_t LOCKED_CACHE_SIZE = 0x4000;
// Some GameCube games (Crash Nitro Kart, Batman: Rise of Sin Tzu) set up a page table and use
// virtual memory at 0x7E000000, paged in from ARAM by their own exception handler. Like
// Dolphin without MMU emulation ("fake VMEM"), these 32 MiB are plain RAM, always present,
// so the game never takes a page fault there.
constexpr uint32_t FAKE_VMEM_ADDR = 0x7E000000;
constexpr uint32_t FAKE_VMEM_SIZE = 0x02000000;

extern uint8_t* g_base;   // host address of guest address 0

bool Memory_Init();

inline uint8_t* GuestPtr(uint32_t addr) { return g_base + addr; }
template <typename T> inline T* GuestPtrT(uint32_t addr) { return (T*)(g_base + addr); }

inline uint8_t Read8(uint32_t a) { return g_base[a]; }
inline uint16_t Read16(uint32_t a) { return _byteswap_ushort(*(uint16_t*)(g_base + a)); }
inline uint32_t Read32(uint32_t a) { return _byteswap_ulong(*(uint32_t*)(g_base + a)); }
inline uint64_t Read64(uint32_t a) { return _byteswap_uint64(*(uint64_t*)(g_base + a)); }
inline void Write8(uint32_t a, uint8_t v) { g_base[a] = v; }
inline void Write16(uint32_t a, uint16_t v) { *(uint16_t*)(g_base + a) = _byteswap_ushort(v); }
inline void Write32(uint32_t a, uint32_t v) { *(uint32_t*)(g_base + a) = _byteswap_ulong(v); }
inline void Write64(uint32_t a, uint64_t v) { *(uint64_t*)(g_base + a) = _byteswap_uint64(v); }

// Translate any guest effective address (cached/uncached/physical) to the canonical
// cached virtual address (0x8xxxxxxx / 0x9xxxxxxx).
inline uint32_t CanonAddr(uint32_t a)
{
    uint32_t phys = a & 0x3FFFFFFF;
    if (phys < MEM1_SIZE) return 0x80000000 | phys;
    if (phys >= 0x10000000 && phys < 0x10000000 + MEM2_SIZE) return 0x80000000 | phys;
    return a;
}
// Physical addresses (as given to DMA engines) to host pointers.
inline uint8_t* PhysPtr(uint32_t phys) { return g_base + (0x80000000 | (phys & 0x1FFFFFFF)); }
// Whether a DMA range is all in RAM (MEM1, or the Wii's MEM2 at 0x10000000). Outside it
// nothing is mapped, so a DMA engine must not touch it (a host crash otherwise).
inline bool PhysRangeOk(uint32_t phys, uint32_t len)
{
    uint32_t p = phys & 0x1FFFFFFF;
    if (p < MEM1_SIZE) return len <= MEM1_SIZE - p;
    if (p >= 0x10000000 && p < 0x10000000 + MEM2_SIZE) return len <= 0x10000000 + MEM2_SIZE - p;
    return false;
}
