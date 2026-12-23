// SPDX-License-Identifier: GPL-3.0-or-later
// nds_code.cpp: see nds_code.h. Which compiled function belongs to an address right now.
//
// Code at an address can change: overlays take turns, programs copy themselves. So a function only
// runs while memory holds the very bytes it was made from. That is checked by their hash when the
// function is first wanted; then the 16-byte pieces it comes from are marked, and a write to a marked
// piece makes the function unchecked again. Memory that never changes is looked at once.
#include "nds_code.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace
{
using namespace melonDS;
constexpr uint32_t kSizes[NdsCodeHook::kRegions] = { ITCMPhysicalSize, MainRAMMaxSize, SharedWRAMSize, ARM7WRAMSize };
constexpr uint32_t kPage = 512;
// Code can only run below the I/O ports; kPiece: the steps in which Find() knows where there is none
constexpr uint32_t kCodeEnd = 0x04000000, kPiece = 4096;

class Code final : public NdsCode
{
public:
    Code(NDS& nds, const NdsCodeModule& module) : m_nds(nds), m_module(module), m_state(module.count, kUnchecked)
    {
        mainMask = &nds.MainRAMMask;
        for (int r = 0; r < kRegions; r++)
        {
            m_marks[r].resize(kSizes[r] / 16);
            m_pages[r].resize(kSizes[r] / kPage);
            marks[r] = m_marks[r].data();
        }
        for (size_t i = 0; i < module.count; i++)
        {
            const NdsCodeFunction& f = module.functions[i];
            for (uint32_t k = 0; k < f.rangeCount; k++)
                for (uint32_t a = f.ranges[k].address & ~15u; a < f.ranges[k].address + f.ranges[k].bytes; a += 16)
                {
                    auto& list = m_at[f.cpu == 7][a | f.thumb];
                    if (list.empty() || list.back() != i) list.push_back((uint32_t)i);
                    if (a < kCodeEnd) m_some[f.cpu == 7][a / kPiece] = true;
                }
        }
    }

    bool Run(ARM& cpu) override
    {
        const int n = (int)cpu.Num;
        // Time left over from before, or an interrupt that is due behind the next instruction: that one is the interpreter's
        if (m_skip[n] || cpu.Cycles || (cpu.IRQ && !(cpu.CPSR & 0x80)))
        {
            m_skip[n] = false;
            counts.interpreted[n]++;
            return false;
        }
        changed = false;
        auto& now = n ? m_nds.ARM7Timestamp : m_nds.ARM9Timestamp;
        const auto& end = n ? m_nds.ARM7Target : m_nds.ARM9Target;
        bool any = false;
        for (;;)
        {
            const bool thumb = cpu.CPSR & 0x20;
            const uint32_t at = cpu.R[15] - (thumb ? 2 : 4);
            const NdsCodeFunction* f = Find(cpu, at, thumb);
            const uint64_t before = counts.compiled[n];
            const bool more = f && f->run(&cpu, at);
            any |= counts.compiled[n] != before;
            if (!more)
            {
                if (any) m_skip[n] = true;
                else counts.interpreted[n]++;
                return any;
            }
            if (nds_code::Attention(&cpu, *this)) return true;
            now += cpu.Cycles;
            cpu.Cycles = 0;
            if (now >= end) return true;
        }
    }

    void Written(Region region, uint32_t offset) override
    {
        auto& page = m_pages[region][offset / kPage];
        for (const uint32_t i : page) m_state[i] = kUnchecked;
        page.clear();
        std::memset(&m_marks[region][offset / kPage * (kPage / 16)], 0, kPage / 16);
        changed = true;
    }

    void WrittenShared(uint32_t num, uint32_t address) override
    {
        const MemRegion& m = num ? m_nds.SWRAM_ARM7 : m_nds.SWRAM_ARM9;
        Check(kShared, (uint32_t)(&m.Mem[address & m.Mask] - m_nds.SharedWRAM));
    }

    void Remapped() override
    {
        for (size_t i = 0; i < m_module.count; i++)
            if (m_module.functions[i].cpu == 7 && m_module.functions[i].ranges[0].address >> 24 == 3) m_state[i] = kUnchecked;
        changed = true;
    }

    void Reset() override
    {
        std::fill(m_state.begin(), m_state.end(), kUnchecked);
        for (int r = 0; r < kRegions; r++)
        {
            std::fill(m_marks[r].begin(), m_marks[r].end(), 0);
            for (auto& page : m_pages[r]) page.clear();
        }
        m_skip[0] = m_skip[1] = false;
        changed = true;
    }

private:
    enum State : uint8_t { kUnchecked, kRight, kWrong };

    const NdsCodeFunction* Find(const ARM& cpu, uint32_t at, bool thumb)
    {
        const int n = (int)cpu.Num;
        // Most instructions without a function run where none was made (the system's own code): say so at once
        if (at >= kCodeEnd || !m_some[n][at / kPiece]) return nullptr;
        // (fast memory lies over whatever else has the address, and its size can change)
        const bool fast = !n && at < static_cast<const ARMv5&>(cpu).ITCMSize;
        if (!n && fast == (at >> 24 == 2)) return nullptr;
        Near& last = m_near[n][at >> 1 & (std::size(m_near[0]) - 1)];   // (not "near": windows.h makes that word nothing)
        if (last.f && last.at == at && last.thumb == thumb && last.fast == fast && m_state[last.f - m_module.functions] == kRight) return last.f;
        const auto it = m_at[n].find((at & ~15u) | thumb);
        if (it == m_at[n].end()) return nullptr;
        for (const uint32_t i : it->second)
        {
            const NdsCodeFunction& f = m_module.functions[i];
            bool inside = false;
            for (uint32_t k = 0; k < f.rangeCount && !inside; k++) inside = at - f.ranges[k].address < f.ranges[k].bytes;
            if (!inside) continue;
            if (m_state[i] == kUnchecked) m_state[i] = Compare(cpu, i);
            if (m_state[i] != kRight) continue;
            last = { &f, at, thumb, fast };
            return &f;
        }
        return nullptr;
    }

    // Where the processor's code at an address really lies
    const uint8_t* Place(const ARM& cpu, uint32_t at, Region& region, uint32_t& offset) const
    {
        if (cpu.Num == 0)
        {
            const auto& nine = static_cast<const ARMv5&>(cpu);
            if (at < nine.ITCMSize) return region = kItcm, offset = at & (ITCMPhysicalSize - 1), &nine.ITCM[offset];
            if (at >> 24 == 2) return region = kMain, offset = at & m_nds.MainRAMMask, &m_nds.MainRAM[offset];
            return nullptr;
        }
        if (at >> 24 == 2) return region = kMain, offset = at & m_nds.MainRAMMask, &m_nds.MainRAM[offset];
        if (at >> 24 != 3) return nullptr;
        if (at < 0x03800000 && m_nds.SWRAM_ARM7.Mem)
        {
            const uint8_t* p = &m_nds.SWRAM_ARM7.Mem[at & m_nds.SWRAM_ARM7.Mask];
            return region = kShared, offset = (uint32_t)(p - m_nds.SharedWRAM), p;
        }
        return region = kWram7, offset = at & (ARM7WRAMSize - 1), &m_nds.ARM7WRAM[offset];
    }

    // Does memory hold what the function was made from? Marks the places either way: a write there can change the answer
    State Compare(const ARM& cpu, uint32_t i)
    {
        const NdsCodeFunction& f = m_module.functions[i];
        uint64_t hash = kNdsCodeHashStart;
        for (uint32_t k = 0; k < f.rangeCount; k++)
            for (uint32_t a = f.ranges[k].address; a < f.ranges[k].address + f.ranges[k].bytes; a += 2)
            {
                Region region = kNone;
                uint32_t offset = 0;
                const uint8_t* p = Place(cpu, a, region, offset);
                if (!p) return kUnchecked;   // (no memory there now)
                hash = (hash ^ (uint64_t)(p[0] | p[1] << 8)) * kNdsCodeHashFactor;
                m_marks[region][offset / 16] = 1;
                auto& page = m_pages[region][offset / kPage];
                // (each function once: a page's list is emptied only when the page is written, while its
                // functions can be checked again many times in between, e.g. after another page of theirs changed)
                if (std::find(page.begin(), page.end(), i) == page.end()) page.push_back(i);
            }
        return hash == f.hash ? kRight : kWrong;
    }

    struct Near { const NdsCodeFunction* f = nullptr; uint32_t at = 0; bool thumb = false, fast = false; };

    NDS& m_nds;
    const NdsCodeModule m_module;
    std::vector<State> m_state;
    std::unordered_map<uint32_t, std::vector<uint32_t>> m_at[2];     // 16 bytes of address (bit 0: Thumb) -> functions
    std::vector<bool> m_some[2] = { std::vector<bool>(kCodeEnd / kPiece), std::vector<bool>(kCodeEnd / kPiece) };   // 4 KB with any of them
    std::vector<uint8_t> m_marks[kRegions];
    std::vector<std::vector<uint32_t>> m_pages[kRegions];            // the functions with marks in 512 bytes
    Near m_near[2][4096];
    bool m_skip[2] = {};
};
}   // namespace

std::unique_ptr<NdsCode> NdsCode::Make(melonDS::NDS& nds, const NdsCodeModule& module)
{
    return std::make_unique<Code>(nds, module);
}
