// SPDX-License-Identifier: GPL-3.0-or-later
// What crash reports (crash_report.cpp) need from Linux: the computer in a few lines and
// process ids. No minidump here (the log has the host backtrace).
#include "../../log.h"
#include "../modules.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <link.h>
#include <filesystem>
#include <signal.h>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <sys/utsname.h>

extern std::string g_gpuDescription;   // renderer: the graphics card (crash_report.cpp)

// the value of "key" in a "key: value" / "KEY=value" file (/proc/cpuinfo, /etc/os-release)
static std::string FileValue(const char* path, const char* key, char sep)
{
    std::string out;
    if (FILE* f = fopen(path, "r"))
    {
        char line[512];
        size_t n = strlen(key);
        while (fgets(line, sizeof(line), f))
            if (!strncmp(line, key, n))
                if (const char* v = strchr(line, sep))
                {
                    out = v + 1;
                    while (!out.empty() && (out.back() == '\n' || out.back() == '"')) out.pop_back();
                    while (!out.empty() && (out.front() == ' ' || out.front() == '"' || out.front() == '\t')) out.erase(0, 1);
                    break;
                }
        fclose(f);
    }
    return out;
}

std::string Platform_HostSummary()
{
    std::string s;
    utsname u{};
    uname(&u);
    std::string os = FileValue("/etc/os-release", "PRETTY_NAME", '=');
    // (utsname's fields are char arrays: libc++'s std::format, Android's, writes a char array whole,
    // NULs and all, and the report read as a C string then ended here; as string_view only the text)
    s += std::format("  system:    {} (kernel {} {})\n", os.empty() ? "Linux" : os,
                     std::string_view(u.release), std::string_view(u.machine));
    std::string cpu = FileValue("/proc/cpuinfo", "model name", ':');
    s += std::format("  processor: {} ({} threads)\n", cpu.empty() ? "?" : cpu, std::thread::hardware_concurrency());
    long pages = sysconf(_SC_PHYS_PAGES), avail = sysconf(_SC_AVPHYS_PAGES), ps = sysconf(_SC_PAGE_SIZE);
    s += std::format("  memory:    {} MB ({} MB free)\n", (long long)pages * ps >> 20, (long long)avail * ps >> 20);
    s += std::format("  graphics:  {}\n", g_gpuDescription.empty() ? "(not started yet)" : g_gpuDescription);
    return s;
}

uint32_t Platform_ProcessId() { return (uint32_t)getpid(); }

bool Platform_ProcessAlive(uint32_t pid) { return kill((pid_t)pid, 0) == 0; }

bool Platform_WriteMiniDump(const std::filesystem::path&, void*) { return false; }
void Platform_CrashState(const std::string&) {}   // (the program writes its own reports here)

// ---------------------------------------------------------------- modules, for stack traces
// (platform/modules.h) An ELF image: where it is loaded and how big it is, its GNU build ID
// (code_id) and the debug ID Sentry derives from it (the first 16 bytes as a GUID, its first
// three fields little-endian, as sentry-native's own module finder does).
namespace
{
struct FindModule
{
    uintptr_t addr;
    PlatformModule* out;
    bool found = false;
};

int OnModule(dl_phdr_info* info, size_t, void* data)
{
    auto& fm = *(FindModule*)data;
    uintptr_t lo = UINTPTR_MAX, hi = 0;
    for (int i = 0; i < info->dlpi_phnum; i++)
        if (info->dlpi_phdr[i].p_type == PT_LOAD)
        {
            lo = std::min<uintptr_t>(lo, info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
            hi = std::max<uintptr_t>(hi, info->dlpi_addr + info->dlpi_phdr[i].p_vaddr + info->dlpi_phdr[i].p_memsz);
        }
    if (fm.addr < lo || fm.addr >= hi) return 0;
    PlatformModule& m = *fm.out;
    m.base = lo;
    m.size = hi - lo;
    m.type = "elf";
    const char* path = info->dlpi_name && *info->dlpi_name ? info->dlpi_name : "";
    if (!*path)
        if (Dl_info di{}; dladdr((void*)fm.addr, &di) && di.dli_fname) path = di.dli_fname;   // the program itself
    m.name = path;
    if (size_t slash = m.name.rfind('/'); slash != std::string::npos) m.name = m.name.substr(slash + 1);
    // the GNU build ID: a PT_NOTE's NT_GNU_BUILD_ID (type 3, owner "GNU")
    for (int i = 0; i < info->dlpi_phnum && m.codeId.empty(); i++)
    {
        if (info->dlpi_phdr[i].p_type != PT_NOTE) continue;
        const uint8_t* p = (const uint8_t*)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
        const uint8_t* end = p + info->dlpi_phdr[i].p_memsz;
        while (p + 12 <= end)
        {
            uint32_t nameSize, descSize, type;
            memcpy(&nameSize, p, 4);
            memcpy(&descSize, p + 4, 4);
            memcpy(&type, p + 8, 4);
            const uint8_t* name = p + 12;
            const uint8_t* desc = name + ((nameSize + 3) & ~3u);
            if (desc + descSize > end) break;
            if (type == 3 && nameSize == 4 && memcmp(name, "GNU", 4) == 0 && descSize >= 16)
            {
                static const char* hex = "0123456789abcdef";
                for (uint32_t j = 0; j < descSize; j++) { m.codeId += hex[desc[j] >> 4]; m.codeId += hex[desc[j] & 15]; }
                uint8_t g[16];
                memcpy(g, desc, 16);
                std::swap(g[0], g[3]); std::swap(g[1], g[2]); std::swap(g[4], g[5]); std::swap(g[6], g[7]);
                for (int j = 0; j < 16; j++)
                {
                    if (j == 4 || j == 6 || j == 8 || j == 10) m.debugId += '-';
                    m.debugId += hex[g[j] >> 4];
                    m.debugId += hex[g[j] & 15];
                }
                break;
            }
            p = desc + ((descSize + 3) & ~3u);
        }
    }
    fm.found = true;
    return 1;
}
}   // namespace

bool Platform_ModuleOf(uintptr_t addr, PlatformModule& out)
{
    FindModule fm{ addr, &out };
    dl_iterate_phdr(OnModule, &fm);
    return fm.found;
}
