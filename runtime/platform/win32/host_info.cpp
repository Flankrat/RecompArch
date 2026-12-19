// SPDX-License-Identifier: GPL-3.0-or-later
// What crash reports (crash_report.cpp) need from Windows: the computer in a few lines,
// process ids and a small minidump.
#include "../../log.h"
#include "../modules.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

extern std::string g_gpuDescription;   // renderer: the graphics card (crash_report.cpp)
DWORD g_crashThreadId = 0;             // the thread that faulted (set by the crash handler)

static std::string RegString(HKEY root, const char* key, const char* value)
{
    char buf[256];
    DWORD size = sizeof(buf);
    if (RegGetValueA(root, key, value, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return "";
    return buf;
}

std::string Platform_HostSummary()
{
    std::string s;
    // Windows version: RtlGetVersion tells the truth (GetVersionEx lies to unmanifested programs)
    RTL_OSVERSIONINFOW v{ sizeof(v) };
    using RtlGetVersionFn = LONG(WINAPI*)(RTL_OSVERSIONINFOW*);
    if (auto fn = (RtlGetVersionFn)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")) fn(&v);
    std::string product = RegString(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "ProductName");
    std::string display = RegString(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "DisplayVersion");
    // Windows 11 still says "Windows 10" in ProductName; the build number tells them apart
    if (v.dwBuildNumber >= 22000 && product.find("Windows 10") == 0) product.replace(8, 2, "11");
    s += std::format("  system:    {} {} (build {})\n", product.empty() ? "Windows" : product, display, v.dwBuildNumber);
    using WineVersionFn = const char*(__cdecl*)();
    if (auto wine = (WineVersionFn)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version"))
        s += std::format("  Wine:      {}\n", wine());
    std::string cpu = RegString(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString");
    s += std::format("  processor: {} ({} threads)\n", cpu.empty() ? "?" : cpu, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
    MEMORYSTATUSEX m{ sizeof(m) };
    GlobalMemoryStatusEx(&m);
    s += std::format("  memory:    {} MB ({} MB free)\n", m.ullTotalPhys >> 20, m.ullAvailPhys >> 20);
    s += std::format("  graphics:  {}\n", g_gpuDescription.empty() ? "(not started yet)" : g_gpuDescription);
    return s;
}

uint32_t Platform_ProcessId() { return GetCurrentProcessId(); }

bool Platform_ProcessAlive(uint32_t pid)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD code = 0;
    bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
}

// A small minidump: the threads' stacks and registers, the loaded modules and the exception,
// no heap or other memory (which would hold the game's data). Opens in Visual Studio/WinDbg
// with the program's .pdb.
bool Platform_WriteMiniDump(const std::filesystem::path& path, void* exceptionInfo)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    // the report runs on a thread of its own: the dump names the one that faulted
    MINIDUMP_EXCEPTION_INFORMATION mei{ g_crashThreadId ? g_crashThreadId : GetCurrentThreadId(), (EXCEPTION_POINTERS*)exceptionInfo, FALSE };
    BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f,
                                (MINIDUMP_TYPE)(MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules),
                                exceptionInfo ? &mei : nullptr, nullptr, nullptr);
    CloseHandle(f);
    return ok;
}

// ---------------------------------------------------------------- modules, for stack traces
// (platform/modules.h) A PE image, from its headers in memory: code_id is its TimeDateStamp
// and SizeOfImage (as symbol servers name it), debug_id the GUID and age of its CodeView
// record (RSDS), which is what its .pdb carries too.
bool Platform_ModuleOf(uintptr_t addr, PlatformModule& out)
{
    HMODULE hm = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)addr, &hm))
        return false;
    const uint8_t* base = (const uint8_t*)hm;
    auto* dos = (const IMAGE_DOS_HEADER*)base;
    auto* nt = (const IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    out.base = (uintptr_t)base;
    out.size = nt->OptionalHeader.SizeOfImage;
    out.type = "pe";
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(hm, path, MAX_PATH);
    out.name = std::filesystem::path(path).filename().string();
    char id[32];
    snprintf(id, sizeof(id), "%08X%x", (unsigned)nt->FileHeader.TimeDateStamp, (unsigned)nt->OptionalHeader.SizeOfImage);
    out.codeId = id;
    const IMAGE_DATA_DIRECTORY& dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    auto* dbg = (const IMAGE_DEBUG_DIRECTORY*)(base + dd.VirtualAddress);
    for (size_t i = 0; dd.VirtualAddress && i < dd.Size / sizeof(IMAGE_DEBUG_DIRECTORY); i++)
    {
        if (dbg[i].Type != IMAGE_DEBUG_TYPE_CODEVIEW || !dbg[i].AddressOfRawData) continue;
        const uint8_t* cv = base + dbg[i].AddressOfRawData;
        if (memcmp(cv, "RSDS", 4) != 0) continue;
        GUID g;
        uint32_t age;
        memcpy(&g, cv + 4, sizeof(g));
        memcpy(&age, cv + 20, 4);
        char d[64];
        snprintf(d, sizeof(d), "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x-%x", (unsigned)g.Data1, g.Data2, g.Data3,
                 g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7], age);
        out.debugId = d;
        out.debugFile = std::filesystem::path((const char*)cv + 24).filename().string();
        break;
    }
    return true;
}
