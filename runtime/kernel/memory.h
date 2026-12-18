// SPDX-License-Identifier: GPL-2.0-or-later
// Guest memory: the host address of every guest address, and big-endian accessors.
#pragma once
#include <cstdint>
#include <cstring>
#include "../platform/compat.h"   // (the byte-swap intrinsics on every platform)

// ---- main memory (24 MiB on both consoles)
// Its real size: DMA bounds and everything else that cares about real memory use this.
constexpr uint32_t MEM1_SIZE = 24u << 20;
// Host mapping of one copy, rounded up to a power of two. The guest's address mask sends the
// part past 24 MiB to memory nobody else uses, and the following copies mirror that, so the
// mapping is repeated every 32 MiB until 128 MiB (a copy-protection check in one game reads
// beyond the 24 MiB end).
// The 32 MiB is what Dolphin allocates for MEM1, and the layout follows Dolphin: it masks a
// physical address below 0x08000000 with its RAM mask (32 MiB - 1), so 0x81800000-0x81FFFFFF
// is memory nothing else uses and 0x82000000-0x87FFFFFF are copies of MEM1 (the Wii's BAT maps
// 256 MiB there). The game is Shaun White Skateboarding: its protection code reads through
// 0x81800000 and on past 0x82000000 (RECOMPARCH-C); before, that was a host fault.
constexpr uint32_t MEM1_MAP_SIZE = 32u << 20;
constexpr uint32_t MEM1_MIRRORS = 4;

// ---- the Wii's second memory, 64 MiB at physical 0x10000000
constexpr uint32_t MEM2_SIZE = 64u << 20;

// ---- other windows
// The half of the data cache the CPU can lock and address as memory
constexpr uint32_t LOCKED_CACHE_ADDR = 0xE0000000;
constexpr uint32_t LOCKED_CACHE_SIZE = 16u << 10;
// 32 MiB that some GameCube games use as virtual memory. Here it is ordinary memory that is
// always mapped, so paging into it never faults.
// (Crash Nitro Kart and Batman: Rise of Sin Tzu set up a page table and use virtual memory at
// 0x7E000000, paged in from ARAM by their own exception handler. This is what Dolphin does
// without MMU emulation, its "fake VMEM".)
constexpr uint32_t FAKE_VMEM_ADDR = 0x7E000000;
constexpr uint32_t FAKE_VMEM_SIZE = 32u << 20;

// Where guest address 0 sits in host memory. All 4 GiB of guest addresses lie in one host
// reservation, so any guest address works as a plain offset from this pointer.
extern uint8_t* g_base;
// Reserves and maps guest memory; false if the host refuses
bool Memory_Init();

// Host pointer for a guest address
inline uint8_t* GuestPtr(uint32_t address) { return g_base + address; }
// Reads, from big-endian guest memory: a byte needs no swapping
inline uint8_t Read8(uint32_t address) { return GuestPtr(address)[0]; }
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
