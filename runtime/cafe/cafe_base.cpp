// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_base.h"

#include "cafe_cpu.h"

COSStaticData coreinit::g_coreinitStaticData;

namespace cafe
{
uint32 g_sda1Base = 0, g_sda2Base = 0;

namespace
{
// Addresses for functions of ours, below the imports' stubs (tools/rpx.py puts those at 0x00E00000)
constexpr uint32 kCallables = 0x00DF0000, kMostCallables = 0x4000;

std::map<std::pair<std::string, std::string>, PPCFunc> s_exports;
PPCFunc s_callables[kMostCallables];
std::atomic<uint32> s_callableCount = 0;     // raised after the entry is written: Find reads without the lock
std::mutex s_callablesLock;
const PPCFuncMapping* s_functions = nullptr;
uint32 s_functionCount = 0;
const CafeImport* s_importNames = nullptr;
PPCFunc* s_imports = nullptr;
uint32 s_importCount = 0;
uint32 s_systemNext = kSystemArea;
}

void AddExport(const char* library, const char* name, PPCFunc function) { s_exports[{library, name}] = function; }
PPCFunc FindExport(const char* library, const char* name)
{
    const auto it = s_exports.find({library, name});
    return it == s_exports.end() ? nullptr : it->second;
}
bool HasLibrary(const char* library)
{
    const auto it = s_exports.lower_bound({library, ""});
    return it != s_exports.end() && it->first.first == library;
}
uint32 MakeCallable(PPCFunc function)
{
    std::lock_guard lock(s_callablesLock);
    const uint32 count = s_callableCount.load(std::memory_order_relaxed);
    const uint32 at = (uint32)(std::find(s_callables, s_callables + count, function) - s_callables);
    if (at == count)
    {
        cemu_assert(count < kMostCallables);
        s_callables[count] = function;
        s_callableCount.store(count + 1, std::memory_order_release);
    }
    return kCallables + 4 * at;
}
static PPCFunc Find(uint32 address)
{
    const uint32 callable = (address - kCallables) / 4;
    if (address >= kCallables && callable < s_callableCount.load(std::memory_order_acquire)) return s_callables[callable];
    const PPCFuncMapping* end = s_functions + s_functionCount;
    const PPCFuncMapping* it = std::lower_bound(s_functions, end, address, [](const PPCFuncMapping& f, uint32 a) { return f.guest < a; });
    if (it != end && it->guest == address) return it->host;
    for (uint32 i = 0; i < s_importCount; i++)
        if (s_importNames[i].address == address) return s_imports[i];
    return nullptr;
}
PPCFunc FindFunction(uint32 address)
{
    const PPCFunc function = Find(address);
    return function ? function : Interpret;
}
bool HasFunction(uint32 address) { return Find(address) != nullptr; }
void SetCode(const PPCFuncMapping* functions, uint32 functionCount, const CafeImport* names, PPCFunc* imports, uint32 importCount)
{
    s_functions = functions;
    s_functionCount = functionCount;
    s_importNames = names;
    s_imports = imports;
    s_importCount = importCount;
}

uint32 AllocSystem(uint32 size, uint32 alignment)
{
    static std::mutex s_lock;            // (the graphics thread asks too)
    std::lock_guard lock(s_lock);
    const uint32 at = (s_systemNext + alignment - 1) & ~(alignment - 1);
    cemu_assert(size <= kSystemAreaEnd - at);
    s_systemNext = at + size;
    return at;
}
void ResetSystem() { s_systemNext = kSystemArea; }
}
