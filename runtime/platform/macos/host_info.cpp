// SPDX-License-Identifier: GPL-3.0-or-later
// What crash reports (crash_report.cpp) need from macOS: the computer in a few lines, process ids
// and the loaded files. No minidump here (the log has the host backtrace).
#include "../../log.h"
#include "../modules.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <signal.h>
#include <string>
#include <sys/sysctl.h>
#include <thread>
#include <unistd.h>

extern std::string g_gpuDescription;   // renderer: the graphics card (crash_report.cpp)

// A text value of the kernel's settings table; "?" if it has none by that name
static std::string SysText(const char* name)
{
    char text[256] = {};
    size_t size = sizeof(text) - 1;
    return sysctlbyname(name, text, &size, nullptr, 0) == 0 && text[0] ? text : "?";
}

std::string Platform_HostSummary()
{
    std::string s;
    s += std::format("  system:    macOS {} (build {}, {})\n", SysText("kern.osproductversion"), SysText("kern.osversion"),
                     SysText("hw.model"));
    s += std::format("  processor: {} ({} threads)\n", SysText("machdep.cpu.brand_string"), std::thread::hardware_concurrency());
    uint64_t bytes = 0;
    size_t size = sizeof(bytes);
    sysctlbyname("hw.memsize", &bytes, &size, nullptr, 0);
    // free now: unused pages and the ones macOS gives back when asked (inactive)
    vm_statistics64_data_t vm{};
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    uint64_t freeBytes = 0;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&vm, &count) == KERN_SUCCESS)
        freeBytes = ((uint64_t)vm.free_count + vm.inactive_count) * (uint64_t)sysconf(_SC_PAGESIZE);
    s += std::format("  memory:    {} MB ({} MB free)\n", bytes >> 20, freeBytes >> 20);
    s += std::format("  graphics:  {}\n", g_gpuDescription.empty() ? "(not started yet)" : g_gpuDescription);
    return s;
}

uint32_t Platform_ProcessId() { return (uint32_t)getpid(); }

bool Platform_ProcessAlive(uint32_t pid) { return kill((pid_t)pid, 0) == 0; }

bool Platform_WriteMiniDump(const std::filesystem::path&, void*) { return false; }

// (platform/modules.h) A Mach-O image: where its segments are, and its UUID (LC_UUID), which is
// both the code and the debug ID Sentry matches the uploaded debug file by.
bool Platform_ModuleOf(uintptr_t addr, PlatformModule& out)
{
    for (uint32_t i = 0; i < _dyld_image_count(); i++)
    {
        const auto* head = (const mach_header_64*)_dyld_get_image_header(i);
        if (!head || head->magic != MH_MAGIC_64) continue;
        const uintptr_t slide = (uintptr_t)_dyld_get_image_vmaddr_slide(i);
        uintptr_t lo = UINTPTR_MAX, hi = 0;
        bool inside = false;
        const uint8_t* uuid = nullptr;
        const uint8_t* at = (const uint8_t*)(head + 1);
        for (uint32_t c = 0; c < head->ncmds; c++)
        {
            const auto* cmd = (const load_command*)at;
            if (cmd->cmd == LC_SEGMENT_64)
            {
                const auto* seg = (const segment_command_64*)at;
                // (__PAGEZERO is no memory; __LINKEDIT of system libraries is shared by all of them)
                if (seg->initprot && strncmp(seg->segname, SEG_LINKEDIT, sizeof(seg->segname)) != 0)
                {
                    const uintptr_t from = slide + (uintptr_t)seg->vmaddr, to = from + (uintptr_t)seg->vmsize;
                    lo = from < lo ? from : lo;
                    hi = to > hi ? to : hi;
                    inside |= addr >= from && addr < to;
                }
            }
            else if (cmd->cmd == LC_UUID) uuid = ((const uuid_command*)at)->uuid;
            at += cmd->cmdsize;
        }
        if (!inside) continue;
        out.base = lo;
        out.size = hi - lo;
        out.type = "macho";
        const char* path = _dyld_get_image_name(i);
        out.name = path ? path : "";
        if (size_t slash = out.name.rfind('/'); slash != std::string::npos) out.name = out.name.substr(slash + 1);
        for (int b = 0; uuid && b < 16; b++)
        {
            if (b == 4 || b == 6 || b == 8 || b == 10) out.debugId += '-';
            out.debugId += std::format("{:02x}", uuid[b]);
            out.codeId += std::format("{:02x}", uuid[b]);
        }
        return true;
    }
    return false;
}
