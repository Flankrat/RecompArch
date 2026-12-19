// SPDX-License-Identifier: GPL-3.0-or-later
#include "../../kernel/memory.h"
#include "../../log.h"
#include <windows.h>
// Guest memory on Windows. One 4 GiB stretch of address space is reserved a single time as a
// placeholder and then cut into pieces; each piece is replaced by a view of a section object
// whose storage is the pagefile. Mapping the same section more than once gives the guest its
// mirrored ranges (physical, cached and uncached), all of which share the very same pages.

uint8_t* g_base = nullptr;

namespace
{
// Our own pointer types for the two calls, built from their documented prototypes; they are
// looked up at run time because older Windows versions don't export them.
using VirtualAlloc2Fn = PVOID(WINAPI*)(HANDLE process, PVOID baseAddress, SIZE_T size, ULONG allocationType,
                                       ULONG pageProtection, MEM_EXTENDED_PARAMETER* extendedParameters,
                                       ULONG parameterCount);
using MapViewOfFile3Fn = PVOID(WINAPI*)(HANDLE fileMapping, HANDLE process, PVOID baseAddress, ULONG64 offset,
                                        SIZE_T viewSize, ULONG allocationType, ULONG pageProtection,
                                        MEM_EXTENDED_PARAMETER* extendedParameters, ULONG parameterCount);

// Size of the guest's whole 32-bit address space.
constexpr uint64_t kGuestSpace = 0x100000000ull;
// The locked cache's section is one allocation granule (64 KiB), the smallest a view can be.
constexpr uint32_t kLockedCacheSection = 0x10000;

// One mapped piece of guest address space: which section and where it goes.
struct View
{
    HANDLE section;
    uint32_t addr;
    uint32_t size;
};

// A section backed by the pagefile (no file of its own), readable and writable.
HANDLE MakeSection(uint64_t size)
{
    return CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, (DWORD)(size >> 32), (DWORD)size, nullptr);
}
}   // namespace

bool Memory_Init()
{
    // 1. the placeholder API lives in kernelbase.dll from Windows 10 version 1803 on
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    if (!kb) kb = LoadLibraryW(L"kernelbase.dll");
    auto virtualAlloc2 = kb ? (VirtualAlloc2Fn)(void*)GetProcAddress(kb, "VirtualAlloc2") : nullptr;
    auto mapViewOfFile3 = kb ? (MapViewOfFile3Fn)(void*)GetProcAddress(kb, "MapViewOfFile3") : nullptr;
    if (!virtualAlloc2 || !mapViewOfFile3)
    {
        LOG_ERROR("memory: this Windows lacks VirtualAlloc2/MapViewOfFile3; Windows 10 version 1803 or later is required");
        return false;
    }

    // 2. hold the whole 4 GiB range as a single placeholder so nothing else lands inside it
    auto* base = (uint8_t*)virtualAlloc2(nullptr, nullptr, (SIZE_T)kGuestSpace, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
                                         PAGE_NOACCESS, nullptr, 0);
    if (!base)
    {
        LOG_ERROR("memory: could not reserve the 4 GiB guest address range (error {})", GetLastError());
        return false;
    }

    // 3. the backing sections; their handles stay open until the process ends
    HANDLE mem1 = MakeSection(MEM1_MAP_SIZE);
    HANDLE mem2 = MakeSection(MEM2_SIZE);
    HANDLE lockedCache = MakeSection(kLockedCacheSection);
    HANDLE fakeVmem = MakeSection(FAKE_VMEM_SIZE);
    if (!mem1 || !mem2 || !lockedCache || !fakeVmem)
    {
        LOG_ERROR("memory: could not create the memory sections (error {})", GetLastError());
        return false;
    }

    // 4. where each section appears in guest address space (17 views)
    View views[17];
    int n = 0;
    views[n++] = { fakeVmem, FAKE_VMEM_ADDR, FAKE_VMEM_SIZE };
    for (uint32_t seg : { 0x00000000u, 0x80000000u, 0xC0000000u }) views[n++] = { mem1, seg, MEM1_MAP_SIZE };
    for (uint32_t seg : { 0x10000000u, 0x90000000u, 0xD0000000u }) views[n++] = { mem2, seg, MEM2_SIZE };
    views[n++] = { lockedCache, LOCKED_CACHE_ADDR, kLockedCacheSection };
    // the further MEM1 copies every 32 MiB after the first, in each of the three segments
    for (uint32_t seg : { 0x00000000u, 0x80000000u, 0xC0000000u })
        for (uint32_t m = 1; m < MEM1_MIRRORS; m++) views[n++] = { mem1, seg + m * MEM1_MAP_SIZE, MEM1_MAP_SIZE };

    // 5a. cut the big placeholder so that every view's range is a placeholder of its own
    for (int i = 0; i < n; i++)
    {
        if (!VirtualFree(base + views[i].addr, views[i].size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER))
        {
            LOG_ERROR("memory: could not split the reservation at guest {:08x} (error {})", views[i].addr, GetLastError());
            return false;
        }
    }
    // 5b. swap each of those placeholders for a view of its section, at exactly that spot
    for (int i = 0; i < n; i++)
    {
        uint8_t* want = base + views[i].addr;
        void* got = mapViewOfFile3(views[i].section, GetCurrentProcess(), want, 0, views[i].size,
                                   MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0);
        if (got != want)
        {
            LOG_ERROR("memory: could not map guest {:08x} in place (error {})", views[i].addr, GetLastError());
            return false;
        }
    }

    // 6. done: guest address 0 is at base
    g_base = base;
    LOG_INFO("memory: guest address space mapped at host {}", (void*)base);
    return true;
}
