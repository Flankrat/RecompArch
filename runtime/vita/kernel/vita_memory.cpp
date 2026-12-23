// SPDX-License-Identifier: GPL-3.0-or-later
#include "vita_memory.h"

#include <algorithm>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#include <cstring>
#endif

namespace vita
{
namespace
{
constexpr uint64_t kSpace = (1ull << 32) + 0x10000;     // (an access that begins at the very end still hits nothing)
constexpr uint64_t kEnd = 0xF0000000;                   // above this nothing is ever given out

uint64_t PagesUp(uint64_t n) { return (n + VitaMemory::kPage - 1) & ~(uint64_t)(VitaMemory::kPage - 1); }
#ifndef _WIN32
// The PC's own pages can be larger than the console's 4 KiB (16 KiB on a Mac with an Apple processor), and
// mprotect only takes whole ones: a PC page that holds any given console page is usable as a whole.
uint64_t HostPage()
{
    static const uint64_t page = [] { const long n = sysconf(_SC_PAGESIZE); return n > 0 ? (uint64_t)n : (uint64_t)VitaMemory::kPage; }();
    return page;
}
#endif
}   // namespace

VitaMemory::VitaMemory()
{
#ifdef _WIN32
    m_base = (uint8_t*)VirtualAlloc(nullptr, kSpace, MEM_RESERVE, PAGE_NOACCESS);
#else
    void* p = mmap(nullptr, kSpace, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    m_base = p == MAP_FAILED ? nullptr : (uint8_t*)p;
#endif
}
VitaMemory::~VitaMemory()
{
    if (!m_base) return;
#ifdef _WIN32
    VirtualFree(m_base, 0, MEM_RELEASE);
#else
    munmap(m_base, kSpace);
#endif
}

bool VitaMemory::Give(uint32_t address, uint32_t size)
{
    const uint32_t start = address & ~(kPage - 1);
    const uint64_t end = PagesUp((uint64_t)address + size);
    if (!m_base || !size || end > kEnd || start < 0x10000 || Find(start, (uint32_t)end, (uint32_t)(end - start), kPage) != start) return false;
#ifdef _WIN32
    if (!VirtualAlloc(m_base + start, end - start, MEM_COMMIT, PAGE_READWRITE)) return false;
#else
    const uint64_t host = HostPage();
    const uint64_t from = start & ~(host - 1), to = (end + host - 1) & ~(host - 1);
    if (mprotect(m_base + from, to - from, PROT_READ | PROT_WRITE)) return false;
#endif
    m_pieces[start] = {(uint32_t)(end - start), false};
    return true;
}
bool VitaMemory::Bar(uint32_t address)
{
    if (address & (kPage - 1) || address < 0x10000 || (uint64_t)address + kPage > kEnd || Find(address, address + kPage, kPage, kPage) != address) return false;
    m_pieces[address] = {kPage, true};
    return true;
}
void VitaMemory::Take(uint32_t address, uint32_t size)
{
    const auto it = m_pieces.find(address & ~(kPage - 1));
    if (it == m_pieces.end() || it->second.size != PagesUp((uint64_t)address + size) - it->first) return;
#ifdef _WIN32
    if (!it->second.barred) VirtualFree(m_base + it->first, it->second.size, MEM_DECOMMIT);
    m_pieces.erase(it);
#else
    const uint64_t first = it->first, last = first + it->second.size;
    const bool barred = it->second.barred;
    m_pieces.erase(it);
    if (barred) return;
    // (mapped anew: that also gives the memory back and leaves zeros for the next one). A PC page that is only
    // partly this piece's is emptied by hand, and closed only when no other piece uses it.
    const uint64_t host = HostPage();
    const uint64_t inner = (first + host - 1) & ~(host - 1), innerEnd = last & ~(host - 1);
    if (inner < innerEnd) mmap(m_base + inner, innerEnd - inner, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
    const auto edge = [&](uint64_t from, uint64_t to)
    {
        if (from >= to) return;
        std::memset(m_base + from, 0, to - from);
        const uint64_t page = from & ~(host - 1);
        for (const auto& [at, piece] : m_pieces)
            if (!piece.barred && at < page + host && (uint64_t)at + piece.size > page) return;
        mprotect(m_base + page, host, PROT_NONE);
    };
    edge(first, std::min(last, inner));
    if (innerEnd >= inner) edge(std::max(first, innerEnd), last);
#endif
}

uint32_t VitaMemory::Find(uint32_t low, uint32_t high, uint32_t size, uint32_t align) const
{
    uint64_t at = ((uint64_t)low + align - 1) & ~(uint64_t)(align - 1);
    auto it = m_pieces.upper_bound((uint32_t)at);
    if (it != m_pieces.begin()) --it;
    for (; it != m_pieces.end(); ++it)
    {
        if ((uint64_t)it->first + it->second.size <= at) continue;
        if (at + size <= it->first) break;
        at = ((uint64_t)it->first + it->second.size + align - 1) & ~(uint64_t)(align - 1);
    }
    return at + size <= high ? (uint32_t)at : 0;
}

bool VitaMemory::Has(uint32_t address, uint32_t size) const
{
    uint64_t at = address;
    const uint64_t end = at + size;
    auto it = m_pieces.upper_bound(address);
    if (it == m_pieces.begin()) return false;
    for (--it; it != m_pieces.end() && it->first <= at; ++it)       // (a range may go over pieces that lie side by side)
    {
        const uint64_t last = (uint64_t)it->first + it->second.size;
        if (last <= at || it->second.barred) return false;
        if (end <= last) return true;
        at = last;
    }
    return false;
}
std::string VitaMemory::Text(uint32_t address, uint32_t most) const
{
    std::string out;
    while (out.size() < most)
    {
        const char c = Read<char>(address + (uint32_t)out.size());
        if (!c) break;
        out += c;
    }
    return out;
}
}   // namespace vita
