// SPDX-License-Identifier: GPL-3.0-or-later
// The console's memory: 4 GiB of the PC's addresses are set aside, and parts of them get real memory as the
// program asks for it. A program's address is then simply added to one pointer.
#include "lv2.h"

#include <algorithm>
#include <map>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace ps3::lv2
{
uint8_t* g_memory = nullptr;
uint8_t g_usable[65536] = {};
void (*g_memory_given)(uint32_t, uint32_t) = nullptr;

namespace
{
constexpr uint32_t kPage = 0x10000; // 64 KiB: the console's smaller size for programs, and larger than any PC's or phone's
constexpr uint32_t kMegabyte = 0x100000;
// Where things go. The program itself lies from 0x00010000 on, homebrew's data from 0x10000000 on.
// The other places are chosen here (unsettled: the console's own choice may differ).
constexpr uint32_t kFreeFirst = kProgramEnd, kFreeEnd = 0x40000000;  // sysMemoryAllocate
constexpr uint32_t kMapFirst = 0x40000000, kMapEnd = 0xC0000000;    // sysMMapperAllocateAddress
constexpr uint32_t kStackFirst = 0xD0000000, kStackEnd = 0xE0000000;
// How much of the console's 256 MiB belongs to a program: 213 MiB (unsettled: PSL1GHT names no number. It was put
// down from general knowledge of the console, without a source to check it against.)
constexpr uint32_t kUserMemory = 0x0D500000;

struct Piece
{
    uint32_t size;
    uint32_t container = 0; // which one it was taken from; 0: the program's memory
};
struct Container // a part of the program's memory that is put aside, for a library to use
{
    uint32_t size, used;
};
std::map<uint32_t, Container> s_containers;
std::map<uint32_t, Piece> s_allocated, s_addresses, s_stacks;
struct Shared // memory without an address yet
{
    uint32_t size, address;
};
std::map<uint32_t, Shared> s_shared;
uint32_t s_next_id = 1, s_used = 0;

uint32_t Up(uint32_t v, uint32_t to) { return (v + to - 1) / to * to; }
// The first gap of `size` bytes in [first, end)
uint32_t FindGap(const std::map<uint32_t, Piece>& pieces, uint32_t first, uint32_t end, uint32_t size, uint32_t align)
{
    uint32_t at = Up(first, align);
    for (const auto& [address, piece] : pieces)
    {
        if (address >= end) break;
        if (address >= at && address - at >= size) return at;
        if (address + piece.size > at) at = Up(address + piece.size, align);
    }
    return at < end && end - at >= size ? at : 0;
}
} // namespace

bool Memory_Start()
{
    constexpr size_t all = (size_t(1) << 32) + kPage; // (a number read from the last address ends behind it)
#ifdef _WIN32
    g_memory = static_cast<uint8_t*>(VirtualAlloc(nullptr, all, MEM_RESERVE, PAGE_NOACCESS));
#else
    void* const p = mmap(nullptr, all, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    g_memory = p == MAP_FAILED ? nullptr : static_cast<uint8_t*>(p);
#endif
    return g_memory != nullptr;
}

bool Memory_Take(uint32_t address, uint32_t size)
{
    if (size == 0) return true;
    const uint32_t first = address / kPage, last = uint32_t((uint64_t(address) + size - 1) / kPage);
    if (last >= std::size(g_usable)) return false;
    for (uint32_t page = first; page <= last; page++)
    {
        if (g_usable[page]) continue;
        uint8_t* const at = g_memory + uint64_t(page) * kPage;
#ifdef _WIN32
        if (!VirtualAlloc(at, kPage, MEM_COMMIT, PAGE_READWRITE)) return false;
#else
        if (mprotect(at, kPage, PROT_READ | PROT_WRITE) != 0) return false;
#endif
        g_usable[page] = 1;
    }
    return true;
}
void Memory_Give(uint32_t address, uint32_t size)
{
    if (g_memory_given) g_memory_given(address, size);
    for (uint32_t page = address / kPage; page < (uint64_t(address) + size) / kPage; page++)
    {
        if (!g_usable[page]) continue;
        uint8_t* const at = g_memory + uint64_t(page) * kPage;
#ifdef _WIN32
        VirtualFree(at, kPage, MEM_DECOMMIT);
#else
        // (a fresh mapping in the same place: the old contents are gone, the addresses stay ours)
        mmap(at, kPage, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
#endif
        g_usable[page] = 0;
    }
}
bool Memory_Usable(uint32_t address, uint64_t size)
{
    if (size > (uint64_t(1) << 32) - address) return false; // (not added up: a size may be anything)
    for (uint64_t page = address / kPage; page * kPage < address + size; page++)
        if (!g_usable[page]) return false;
    return true;
}

uint32_t Memory_NewStack(uint32_t size)
{
    // a page nobody can touch between any two: running over the end is noticed
    const uint32_t at = FindGap(s_stacks, kStackFirst, kStackEnd, size + kPage, kPage);
    if (at == 0 || !Memory_Take(at + kPage, size)) return 0;
    s_stacks[at] = { size + kPage };
    return at + kPage;
}
void Memory_FreeStack(uint32_t address)
{
    const auto piece = s_stacks.find(address - kPage);
    if (piece == s_stacks.end()) return;
    Memory_Give(address, piece->second.size - kPage);
    s_stacks.erase(piece);
}

std::string ReadText(uint32_t address, size_t most)
{
    std::string text;
    while (text.size() < most && Memory_Usable(address, 1) && g_memory[address]) text += char(g_memory[address++]);
    return text;
}

namespace
{
uint32_t PageSize(uint64_t flags) // 0: neither of the two there are
{
    const uint64_t size = flags & 0xF00;
    return size == 0x400 || size == 0 ? kMegabyte : size == 0x200 ? kPage : 0;
}

uint32_t AllocateFrom(uint32_t size, uint32_t container, uint64_t flags, uint32_t answer)
{
    const uint32_t page = PageSize(flags);
    if (page == 0 || size == 0 || size % page) return kInvalid;
    const auto from = s_containers.find(container);
    if (container && from == s_containers.end()) return kNoSuchId;
    if (size > (container ? from->second.size - from->second.used : kUserMemory - s_used)) return kNoMemory;
    const uint32_t at = FindGap(s_allocated, kFreeFirst, kFreeEnd, size, page);
    if (at == 0 || !Memory_Take(at, size)) return kNoMemory;
    s_allocated[at] = { size, container };
    (container ? from->second.used : s_used) += size;
    Write<uint32_t>(answer, at);
    return kOk;
}
uint32_t Allocate(uint32_t size, uint64_t flags, uint32_t answer) { return AllocateFrom(size, 0, flags, answer); }
uint32_t NewContainer(uint32_t answer, uint32_t size)
{
    size = size / kMegabyte * kMegabyte; // whole MiB (that it is rounded down is unsettled)
    if (size == 0 || size > kUserMemory - s_used) return kNoMemory;
    s_used += size;
    s_containers[s_next_id] = { size, 0 };
    Write<uint32_t>(answer, s_next_id++);
    return kOk;
}
uint32_t EndContainer(uint32_t id)
{
    const auto c = s_containers.find(id);
    if (c == s_containers.end()) return kNoSuchId;
    if (c->second.used) return kBusy;
    s_used -= c->second.size;
    s_containers.erase(c);
    return kOk;
}
uint32_t Free(uint32_t address)
{
    const auto piece = s_allocated.find(address);
    if (piece == s_allocated.end()) return kInvalid;
    Memory_Give(address, piece->second.size);
    (piece->second.container ? s_containers[piece->second.container].used : s_used) -= piece->second.size;
    s_allocated.erase(piece);
    return kOk;
}

// Addresses alone, then memory alone, then the one put to the other
uint32_t AllocateAddress(uint32_t size, uint64_t, uint32_t align, uint32_t answer)
{
    constexpr uint32_t least = 0x10000000; // steps of 256 MiB, as homebrew asks for it (unsettled)
    if (size == 0 || size % least || align % least) return kInvalid;
    const uint32_t at = FindGap(s_addresses, kMapFirst, kMapEnd, size, std::max(align, least));
    if (at == 0) return kNoMemory;
    s_addresses[at] = { size };
    Write<uint32_t>(answer, at);
    return kOk;
}
uint32_t FreeAddress(uint32_t address)
{
    const auto piece = s_addresses.find(address);
    if (piece == s_addresses.end()) return kInvalid;
    for (const auto& [id, m] : s_shared)
        if (m.address >= address && m.address - address < piece->second.size) return kBusy;
    s_addresses.erase(piece);
    return kOk;
}
uint32_t AllocateShared(uint32_t size, uint64_t flags, uint32_t answer)
{
    const uint32_t page = PageSize(flags);
    if (page == 0 || size == 0 || size % page) return kInvalid;
    if (size > kUserMemory - s_used) return kNoMemory;
    s_used += size;
    s_shared[s_next_id] = { size, 0 };
    Write<uint32_t>(answer, s_next_id++);
    return kOk;
}
uint32_t FreeShared(uint32_t id)
{
    const auto m = s_shared.find(id);
    if (m == s_shared.end()) return kNoSuchId;
    if (m->second.address) return kBusy;
    s_used -= m->second.size;
    s_shared.erase(m);
    return kOk;
}
uint32_t Map(uint32_t address, uint32_t id, uint64_t)
{
    const auto m = s_shared.find(id);
    if (m == s_shared.end()) return kNoSuchId;
    if (m->second.address) return kBusy; // (the console can map it twice; nothing here has needed that yet)
    const auto space = s_addresses.upper_bound(address);
    if (address % kPage || space == s_addresses.begin()) return kInvalid;
    const auto& [first, piece] = *std::prev(space);
    if (address - first >= piece.size || piece.size - (address - first) < m->second.size) return kInvalid;
    for (uint32_t k = 0; k < m->second.size; k += kPage)
        if (Memory_Usable(address + k, 1)) return kBusy;
    if (!Memory_Take(address, m->second.size)) return kNoMemory;
    m->second.address = address;
    return kOk;
}
uint32_t SearchAndMap(uint32_t start, uint32_t id, uint64_t flags, uint32_t answer)
{
    const auto m = s_shared.find(id);
    const auto space = s_addresses.find(start);
    if (m == s_shared.end()) return kNoSuchId;
    if (space == s_addresses.end()) return kInvalid;
    const uint32_t size = m->second.size, step = size % kMegabyte ? kPage : kMegabyte;
    for (uint32_t at = 0; space->second.size - at >= size; at += step)
    {
        const uint32_t e = Map(start + at, id, flags);
        if (e == kBusy && !m->second.address) continue;
        if (e == kOk) Write<uint32_t>(answer, start + at);
        return e;
    }
    return kNoMemory;
}
uint32_t Unmap(uint32_t address, uint32_t answer)
{
    for (auto& [id, m] : s_shared)
        if (m.address == address && address)
        {
            Memory_Give(address, m.size); // (its contents go too; a program that maps it again elsewhere would need them: unsettled)
            m.address = 0;
            Write<uint32_t>(answer, id);
            return kOk;
        }
    return kInvalid;
}
uint32_t UserMemorySize(uint32_t answer)
{
    Write<uint32_t>(answer, kUserMemory);
    Write<uint32_t>(answer + 4, kUserMemory - s_used);
    return kOk;
}
} // namespace

void Memory_AddCalls()
{
    AddCalls({ { 348, LV2_CALL(Allocate) }, { 349, LV2_CALL(Free) }, { 324, LV2_CALL(NewContainer) }, { 325, LV2_CALL(EndContainer) },
               { 350, LV2_CALL(AllocateFrom) }, { 330, LV2_CALL(AllocateAddress) }, { 331, LV2_CALL(FreeAddress) },
               { 337, LV2_CALL(SearchAndMap) }, { 352, LV2_CALL(UserMemorySize) } });
    AddLibrary({ { "sysPrxForUser", 0xB257540B, LV2_CALL(AllocateShared) }, { "sysPrxForUser", 0x409AD939, LV2_CALL(FreeShared) },
                 { "sysPrxForUser", 0xDC578057, LV2_CALL(Map) }, { "sysPrxForUser", 0x4643BA6E, LV2_CALL(Unmap) } });
}
} // namespace ps3::lv2
