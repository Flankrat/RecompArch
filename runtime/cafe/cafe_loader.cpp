// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_loader.h"

#include <array>
#include <cstdio>
#include <set>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#include "cafe_missing.h"
#include "common/PPCCallback.h"

namespace cafe
{
namespace
{
constexpr uint32 kMagic = 0x5243494D, kVersion = 2;    // "RCIM" (cafe_recomp.py's image())
constexpr uint32 kStubs = 0xFFFFFFFF;                   // a segment that belongs to no module
constexpr uint32 kSystemHandle = 0x10000;               // handles of the console's own libraries

struct Segment { uint32 address, size; std::vector<uint8> bytes; };
struct Module
{
    std::string name;
    uint32 entry, codeStart, codeEnd, dataStart, dataEnd, tablesStart, tablesEnd, late, tlsStart, tlsSize;
    std::vector<Segment> segments;
    std::map<std::string, uint32> functions, data;
    bool loaded = false, entered = false;
    RPLModule asCemu{};
};
std::vector<Module> s_modules;       // the program first
std::vector<Segment> s_stubs;
std::map<std::pair<std::string, std::string>, uint32> s_dataItems;
std::vector<std::string> s_systemLibraries;   // those the game asked for while running
uint32 s_dataEnd = MEMORY_MEM2_AREA_ADDR;
std::vector<std::string> s_arguments;

uint32 Crc32(const uint8* data, size_t size)          // (as zlib has it)
{
    static const std::array<uint32, 256> table = [] {
        std::array<uint32, 256> t{};
        for (uint32 i = 0; i < 256; i++)
        {
            uint32 v = i;
            for (int bit = 0; bit < 8; bit++) v = v & 1 ? v >> 1 ^ 0xEDB88320 : v >> 1;
            t[i] = v;
        }
        return t;
    }();
    uint32 crc = 0xFFFFFFFF;
    for (size_t i = 0; i < size; i++) crc = crc >> 8 ^ table[(crc ^ data[i]) & 0xFF];
    return ~crc;
}

class Reader
{
public:
    explicit Reader(std::vector<uint8> bytes) : m_bytes(std::move(bytes)) {}
    bool Good() const { return m_good; }
    uint32 Number()
    {
        const uint8* p = Take(4);
        return p ? (uint32)p[0] << 24 | (uint32)p[1] << 16 | (uint32)p[2] << 8 | p[3] : 0;
    }
    std::string Text() { const uint32 n = Number(); const uint8* p = Take(n); return p ? std::string((const char*)p, n) : std::string(); }
    std::vector<uint8> Bytes(uint32 n) { const uint8* p = Take(n); return p ? std::vector<uint8>(p, p + n) : std::vector<uint8>(); }
private:
    const uint8* Take(uint32 n)
    {
        if (!m_good || n > m_bytes.size() - m_at) { m_good = false; return nullptr; }
        m_at += n;
        return m_bytes.data() + m_at - n;
    }
    std::vector<uint8> m_bytes;
    size_t m_at = 0;
    bool m_good = true;
};

std::string WithoutPath(std::string name)   // "content/lib.rpl" -> "lib"
{
    name.erase(0, name.find_last_of("/\\") + 1);
    return name.substr(0, name.find_last_of('.'));
}
Module* FindModule(const std::string& name)
{
    for (Module& module : s_modules)
        if (module.name == name) return &module;
    return nullptr;
}
Module* FromHandle(uint32 handle) { return handle >= 1 && handle <= s_modules.size() ? &s_modules[handle - 1] : nullptr; }
void PutInMemory(const std::vector<Segment>& segments)
{
    for (const Segment& s : segments)
    {
        if (!s.bytes.empty()) memcpy(memory_base + s.address, s.bytes.data(), s.bytes.size());
        memset(memory_base + s.address + s.bytes.size(), 0, s.size - s.bytes.size());
    }
}
void Load(Module& module)
{
    PutInMemory(module.segments);
    module.loaded = true;
    module.entered = false;
}
}

// Everything else is out of bounds: an access there is a crash with an address, not a wrong value.
static constexpr struct { uint32 start, size; } kAreas[] = {
    { 0x00E00000, 0x00200000 },          // stubs of the console's functions (tools/rpx.py)
    { 0x01000000, 0x00800000 },          // the console's data items
    { MEMORY_CODE_AREA_ADDR, 0x0E000000 },   // the game's code, and at its end the system area (cafe_base.h)
    { MEMORY_MEM2_AREA_ADDR, MEMORY_MEM2_AREA_END - MEMORY_MEM2_AREA_ADDR },
    { MEMORY_FGBUCKET_AREA_ADDR, MEMORY_FGBUCKET_AREA_SIZE },
    { 0xE8000000, 0x02000000 },          // pictures seen in rows (the tiling aperture)
    { MEMORY_MEM1_AREA_ADDR, MEMORY_MEM1_AREA_SIZE },
    { 0xF8000000, 0x02000000 },          // fonts and other shared data
    { 0xFFC00000, 0x00005000 }, { 0xFFC40000, 0x00005000 }, { 0xFFC80000, 0x00005000 },   // the cores' locked caches
    { 0xFFFFF000, 0x00001000 },
};
static bool IsMemory(uint32 address, uint32 size)
{
    for (const auto& area : kAreas)
        if (address >= area.start && (uint64)address + size <= (uint64)area.start + area.size) return true;
    return false;
}

uint8* MapConsoleMemory()
{
    static uint8* s_memory = nullptr;
    if (s_memory) return s_memory;
#ifdef _WIN32
    uint8* memory = (uint8*)VirtualAlloc(nullptr, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS);
    if (!memory) return nullptr;
    for (const auto& area : kAreas)
        if (!VirtualAlloc(memory + area.start, area.size, MEM_COMMIT, PAGE_READWRITE)) return nullptr;
#else
    uint8* memory = (uint8*)mmap(nullptr, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (memory == MAP_FAILED) return nullptr;
    // Whole pages of this system: 4 KB on PCs, 16 KB on Apple silicon and some phones (there the last
    // area, 4 KB at the very end, begins inside a page)
    const uint64 page = (uint64)sysconf(_SC_PAGESIZE);
    for (const auto& area : kAreas)
    {
        const uint64 from = area.start & ~(page - 1), to = ((uint64)area.start + area.size + page - 1) & ~(page - 1);
        if (mprotect(memory + from, to - from, PROT_READ | PROT_WRITE)) return nullptr;
    }
#endif
    return s_memory = memory;
}

bool LoadImageFile(const std::string& path, std::string& error)
{
    std::vector<uint8> bytes;
    if (FILE* f = fopen(path.c_str(), "rb"))
    {
        uint8 part[65536];
        for (size_t n; (n = fread(part, 1, sizeof part, f)) > 0;) bytes.insert(bytes.end(), part, part + n);
        fclose(f);
    }
    else
    {
        error = "the game's prepared files are missing: " + path;
        return false;
    }
    return LoadImageBytes(std::move(bytes), error);
}
bool LoadImageBytes(std::vector<uint8> bytes, std::string& error)
{
    const auto last = [&](size_t back) { return (uint32)bytes[bytes.size() - back]; };
    const bool whole = bytes.size() > 4 && Crc32(bytes.data(), bytes.size() - 4) == (last(4) << 24 | last(3) << 16 | last(2) << 8 | last(1));
    Reader in(std::move(bytes));
    s_modules.clear();
    s_stubs.clear();
    s_dataItems.clear();
    s_systemLibraries.clear();
    error = "the game's prepared files are damaged or from another version; build the game again";
    if (!whole || in.Number() != kMagic || in.Number() != kVersion) return false;
    g_sda1Base = in.Number();
    g_sda2Base = in.Number();
    s_dataEnd = in.Number();
    for (uint32 n = in.Number(); n && in.Good(); n--)
    {
        Module m;
        m.name = in.Text();
        for (uint32* field : { &m.entry, &m.codeStart, &m.codeEnd, &m.dataStart, &m.dataEnd, &m.tablesStart, &m.tablesEnd, &m.late, &m.tlsStart, &m.tlsSize })
            *field = in.Number();
        s_modules.push_back(std::move(m));
    }
    for (uint32 n = in.Number(); n && in.Good(); n--)
    {
        const uint32 module = in.Number(), address = in.Number(), size = in.Number(), stored = in.Number();
        Segment segment{ address, size, in.Bytes(stored) };        // (the rest is zeros)
        if (module != kStubs && module >= s_modules.size()) return false;
        if (stored > size || !IsMemory(address, size)) return false;
        (module == kStubs ? s_stubs : s_modules[module].segments).push_back(std::move(segment));
    }
    for (uint32 n = in.Number(); n && in.Good(); n--)
    {
        const std::string library = in.Text(), name = in.Text();
        s_dataItems[{library, name}] = in.Number();
    }
    for (uint32 n = in.Number(); n && in.Good(); n--)
    {
        const uint32 module = in.Number(), isData = in.Number();
        const std::string name = in.Text();
        const uint32 address = in.Number();
        if (module >= s_modules.size()) return false;
        (isData ? s_modules[module].data : s_modules[module].functions)[name] = address;
    }
    if (!in.Good() || s_modules.empty()) return false;
    error.clear();
    PutInMemory(s_stubs);
    for (Module& module : s_modules)
    {
        if (!module.late) Load(module);
        // the name the game can ask for, in its memory
        const uint32 at = AllocSystem((uint32)module.name.size() + 1, 4);
        memcpy(memory_base + at, module.name.c_str(), module.name.size() + 1);
        module.asCemu = { MEMPTR<char>(at), MEMPTR<void>(module.codeStart), MEMORY_CODE_AREA_ADDR, module.codeEnd - module.codeStart,
                          module.dataStart, MEMORY_MEM2_AREA_ADDR, module.dataEnd - module.dataStart };
    }
    s_arguments = { s_modules[0].name + ".rpx" };
    return true;
}
void BindImports(const GameCode& code)
{
    SetCode(code.functions, code.functionCount, code.importNames, code.imports, code.importCount);
    PrepareMissing(code.importNames, code.importCount);
    *code.missing = MissingImport;
    std::string without;
    for (uint32 i = 0; i < code.importCount; i++)
        if (const PPCFunc function = FindExport(code.importNames[i].library, code.importNames[i].name)) code.imports[i] = function;
        else without += std::format(" {}.{}", code.importNames[i].library, code.importNames[i].name);
    if (!without.empty()) LOG_WARN("the game imports functions that are not there yet:{}", without);
}

uint32 DataItemAddress(const char* library, const char* name, uint32 size)
{
    uint32& address = s_dataItems[{library, name}];
    if (!address) address = AllocSystem(size, 32);
    else cemu_assert(size <= 0x800);         // (the room tools/rpx.py gives each)
    return address;
}
MPTR CodeEnd()
{
    MPTR end = 0;
    for (const auto& module : s_modules) end = std::max<MPTR>(end, module.codeEnd);
    return end;
}
MPTR ProgramEntry() { return s_modules[0].entry; }
MPTR ProgramExport(const char* name)
{
    const auto it = s_modules[0].functions.find(name);
    return it == s_modules[0].functions.end() ? 0 : it->second;
}
const std::vector<std::string>& ProgramArguments() { return s_arguments; }
// (as many as coreinit_Init.cpp has room for: 32 words, 4 KB; they come from a file of the player's)
void AddArguments(const std::vector<std::string>& arguments)
{
    size_t used = s_arguments[0].size() + 1;
    for (const std::string& one : arguments)
    {
        used += one.size() + 1;
        if (s_arguments.size() == 32 || used > 0x1000) return;
        s_arguments.push_back(one);
    }
}
}

using namespace cafe;

uint32 RPLLoader_GetHandleByModuleName(const char* name)
{
    const std::string plain = WithoutPath(name);
    if (const Module* module = FindModule(plain)) return module->loaded ? (uint32)(module - s_modules.data()) + 1 : RPL_INVALID_HANDLE;
    if (!HasLibrary(plain.c_str())) return RPL_INVALID_HANDLE;
    const auto it = std::find(s_systemLibraries.begin(), s_systemLibraries.end(), plain);
    if (it == s_systemLibraries.end()) return s_systemLibraries.push_back(plain), kSystemHandle + (uint32)s_systemLibraries.size() - 1;
    return kSystemHandle + (uint32)(it - s_systemLibraries.begin());
}
RPLModule* RPLLoader_GetModuleByName(const char* name)
{
    Module* module = FindModule(WithoutPath(name));
    return module && module->loaded ? &module->asCemu : nullptr;
}
std::string RPLLoader_GetModuleNameByHandle(uint32 handle)
{
    if (const Module* module = FromHandle(handle)) return module->name;
    return handle >= kSystemHandle && handle - kSystemHandle < s_systemLibraries.size() ? s_systemLibraries[handle - kSystemHandle] : "";
}
uint32 RPLLoader_GetMainModuleHandle() { return 1; }
std::vector<RPLModule*> RPLLoader_GetModuleList()
{
    std::vector<RPLModule*> list;
    for (Module& module : s_modules)
        if (module.loaded) list.push_back(&module.asCemu);
    return list;
}
MPTR RPLLoader_FindModuleOrHLEExport(uint32 handle, uint32 isData, const char* name)
{
    if (const Module* module = FromHandle(handle))
    {
        const auto& table = isData ? module->data : module->functions;
        const auto it = table.find(name);
        return it == table.end() ? 0 : it->second;
    }
    const std::string library = RPLLoader_GetModuleNameByHandle(handle);
    if (isData)
    {
        const auto it = s_dataItems.find({library, name});
        return it == s_dataItems.end() ? 0 : it->second;
    }
    const PPCFunc function = FindExport(library.c_str(), name);
    if (!function) LOG_WARN("the game asks for {}.{} while it runs, which is not there yet", library, name);
    return function ? MakeCallable(function) : 0;
}
void RPLLoader_Load(const char* name)
{
    if (Module* module = FindModule(WithoutPath(name)); module && !module->loaded)
    {
        Load(*module);
        RPLLoader_CallEntrypoints();
    }
}
void RPLLoader_CallEntrypoints()
{
    for (size_t i = 1; i < s_modules.size(); i++)     // (the program's own is called last, by coreinit_start)
        if (Module& module = s_modules[i]; module.loaded && !module.entered)
        {
            module.entered = true;
            PPCCoreCallback((MPTR)module.entry, (uint32)i + 1, (uint32)1);   // rpl_entry(handle, loaded)
        }
}
uint32 RPLLoader_GetDataAllocatorAddr() { return s_dataEnd; }
sint16 RPLLoader_GetMaxTLSModuleIndex() { return (sint16)s_modules.size(); }
bool RPLLoader_GetTLSDataByTLSIndex(sint16 index, uint8** data, sint32* size)
{
    const Module* module = FromHandle((uint32)index);
    if (!module || !module->tlsSize) return false;
    *data = memory_base + module->tlsStart;
    *size = (sint32)module->tlsSize;
    return true;
}
