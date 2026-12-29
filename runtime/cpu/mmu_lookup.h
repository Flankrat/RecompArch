// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Where a virtual address of a paging game lies in memory, looked up as a PowerPC 750 does: the
// data BATs as the game set them, then its hashed page table. Looking up runs none of the game's
// code: a page that isn't mapped is answered with "no", and what happens then is the caller's
// choice (cpu.cpp: ppc_mmu_translate runs the game's page fault handler and looks again;
// Cpu_MmuLookup hands the "no" on). In a header of its own so that tools/mmu_test uses the same code.
#include "../kernel/memory.h"

#include <cstdint>

struct MmuLookup
{
    // one page looked up before
    struct Entry
    {
        uint32_t vpage = ~0u, ppage = 0;
        bool changed = false;
    };
    Entry cache[1024];

    void Flush()
    {
        for (Entry& t : cache) t.vpage = ~0u;
    }

    // the data BATs (0-3, and 4-7): BEPI/BL in the upper word, BRPN in the lower. bats: the
    // registers as cpu.cpp keeps them (528-543, then 560-575)
    static bool Bat(const uint32_t* bats, uint32_t ea, uint32_t& pa)
    {
        for (int i = 0; i < 8; i++)
        {
            const uint32_t at = i < 4 ? 8 + 2 * i : 24 + 2 * (i - 4);   // (536 and 568 on)
            const uint32_t u = bats[at], l = bats[at + 1];
            if (!(u & 2)) continue;   // not valid in supervisor mode (the game runs supervisor)
            const uint32_t mask = ((u >> 2) & 0x7FF) << 17 | 0x1FFFF;
            if ((ea & ~mask) != (u & 0xFFFE0000 & ~mask)) continue;
            pa = (l & 0xFFFE0000 & ~mask) | (ea & mask);
            return true;
        }
        return false;
    }

    // the hashed page table: primary then secondary PTEG, 8 entries of 8 bytes each
    static bool PageTable(uint32_t sdr1, uint32_t sr, uint32_t ea, bool write, uint32_t& pa)
    {
        if (sr & 0x80000000) return false;   // a direct-store segment: not used by games
        const uint32_t vsid = sr & 0xFFFFFF;
        const uint32_t pageIndex = (ea >> 12) & 0xFFFF, api = (ea >> 22) & 0x3F;
        const uint32_t htabOrg = sdr1 & 0xFFFF0000, hashMask = ((sdr1 & 0x1FF) << 10) | 0x3FF;
        uint32_t hash = (vsid & 0x7FFFF) ^ pageIndex;
        for (int h = 0; h < 2; h++, hash = ~hash)
        {
            const uint32_t pteg = htabOrg | ((hash & hashMask) << 6);
            const uint32_t want = 0x80000000u | (vsid << 7) | ((uint32_t)h << 6) | api;
            for (int k = 0; k < 8; k++)
            {
                const uint32_t pteAddr = 0x80000000u | (pteg + 8 * k);
                if (Read32(pteAddr) != want) continue;
                const uint32_t pte1 = Read32(pteAddr + 4);
                // referenced, and changed on a write: the game's pager reads these
                const uint32_t upd = pte1 | 0x100 | (write ? 0x80 : 0);
                if (upd != pte1) Write32(pteAddr + 4, upd);
                pa = (pte1 & 0xFFFFF000) | (ea & 0xFFF);
                return true;
            }
        }
        return false;
    }

    // Where ea is reached now (at: an address in the cached mirror of memory, or ea itself for what a
    // BAT maps outside RAM); false: not mapped
    bool Find(const uint32_t* bats, uint32_t sdr1, uint32_t sr, uint32_t ea, bool write, uint32_t& at)
    {
        // the cache (an entry made by a read doesn't serve a write: the page's changed bit is set
        // by the page table walk)
        const uint32_t vpage = ea >> 12;
        Entry& t = cache[vpage & 1023];
        if (t.vpage == vpage && (!write || t.changed))
        {
            at = 0x80000000u | (t.ppage << 12) | (ea & 0xFFF);
            return true;
        }
        uint32_t pa;
        // the data BATs: RAM in the mirror, anything else (the locked cache at 0xE0000000:
        // Pokemon XD's scratchpad) as it is
        if (Bat(bats, ea, pa))
        {
            at = pa < 0x14000000 ? pa | 0x80000000 : ea;
            return true;
        }
        if (!PageTable(sdr1, sr, ea, write, pa)) return false;
        t.vpage = vpage;
        t.ppage = (pa >> 12) & 0x1FFFF;
        t.changed = write;
        at = 0x80000000u | (pa & 0x1FFFFFFF);
        return true;
    }
};
