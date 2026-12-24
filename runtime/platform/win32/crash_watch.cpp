// SPDX-License-Identifier: GPL-3.0-or-later
#include "crash_watch.h"
#include "app_info.h"
#include "../../crash_report.h"
#include "../../log.h"
#include "../modules.h"
#include "../platform.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dbghelp.h>
#include <filesystem>
#include <format>
#include <sstream>
#include <vector>
#pragma comment(lib, "dbghelp.lib")

namespace fs = std::filesystem;

// host_info.cpp: which process the modules and the minidump are of (null: this one)
void Platform_ModulesOf(HANDLE process);
bool Platform_WriteMiniDumpOf(const fs::path& path, HANDLE process, DWORD thread, const void* pointersThere, const CONTEXT& context);

extern bool g_noMessageBox;
extern uint32_t g_framesPresented;
extern std::string g_gpuDescription;

namespace
{
constexpr DWORD kReportMs = 60000;    // the program waits this long for the watcher's report
constexpr DWORD kDumpMs = 20000;      // the watcher for the minidump, written and cleaned
constexpr DWORD kDetailsMs = 8000;    // the watcher for what the program adds
constexpr int kMaxFrames = 62;

struct Share
{
    DWORD size;                       // sizeof(Share): both are the same program, but better sure
    // as the program runs. Written by one thread at a time (crash_report.cpp), read after a crash:
    // the text is written into the half not in use, then the halves change places
    volatile LONG half;
    char state[2][16384];
    const uint32_t* framesPresented;  // (an address in the program)
    // on a crash
    DWORD thread;
    BOOL hasException, noBox;
    const void* pointers;             // the EXCEPTION_POINTERS, in the program
    EXCEPTION_RECORD record;
    CONTEXT context;
    char why[1024];
    // the watcher's answer
    LONG frameCount;
    void* frames[kMaxFrames];
    char reportDir[1024];
    // the program's
    char details[65536];
};

// The handles the two have in common: the same numbers in both (the watcher inherits them)
struct Common
{
    HANDLE section = nullptr, process = nullptr;
    HANDLE crashed = nullptr, reported = nullptr, detailed = nullptr;   // events
};
Common s_common;
Share* s_share = nullptr;
HANDLE s_watcher = nullptr;           // the program's: its watcher
std::string s_state;                  // the last state, kept until there is a watcher
std::atomic<DWORD> s_detailsThread{ 0 };
void (*s_details)() = nullptr;

void Copy(char* to, size_t size, const char* from)
{
    size_t n = 0;
    for (; from && from[n] && n + 1 < size; n++) to[n] = from[n];
    to[n] = '\0';
}

void ShareState()
{
    if (!s_share) return;
    const LONG next = !s_share->half;
    Copy(s_share->state[next], sizeof(s_share->state[next]), s_state.c_str());
    InterlockedExchange(&s_share->half, next);
}

DWORD WINAPI DetailsThread(void*)
{
    s_detailsThread = GetCurrentThreadId();
    s_details();
    CrashWatch_DetailsDone();
    return 0;
}

// ---------------------------------------------------------------- the watcher

// The crashed thread's stack, innermost first, read from outside by the loaded files' unwind tables
std::vector<void*> ReadStack(HANDLE process, DWORD threadId, CONTEXT context)
{
    std::vector<void*> out;
    SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
    // (a search path of our own: _NT_SYMBOL_PATH could name a server on the network)
    if (!SymInitializeW(process, Platform_ExeDir().c_str(), TRUE)) LOG_WARN("crash watch: no list of loaded files ({})", GetLastError());
    HANDLE thread = OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, threadId);
    STACKFRAME64 f{};
    f.AddrPC = { context.Rip, 0, AddrModeFlat };
    f.AddrStack = { context.Rsp, 0, AddrModeFlat };
    f.AddrFrame = { context.Rbp, 0, AddrModeFlat };
    while ((int)out.size() < kMaxFrames &&
           StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &f, &context, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr) &&
           f.AddrPC.Offset)
        out.push_back((void*)(uintptr_t)f.AddrPC.Offset);
    if (thread) CloseHandle(thread);
    if (out.empty()) out.push_back((void*)(uintptr_t)context.Rip);
    return out;
}

// "exception C0000005 in <file> (fault address 8)": the program itself names the game's function later
std::string WhatOf(const Share& s)
{
    if (!s.hasException) return std::string("the program stopped: ") + s.why;
    const EXCEPTION_RECORD& r = s.record;
    PlatformModule m;
    const bool known = Platform_ModuleOf((uintptr_t)s.context.Rip, m);
    const std::string own = Platform_ExePath().filename().string();
    const uintptr_t fault = r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2 ? (uintptr_t)r.ExceptionInformation[1] : 0;
    return std::format("exception {:08X} in {} (fault address {:x})", r.ExceptionCode, !known || m.name == own ? "the program's own code" : m.name, fault);
}

// Takes the program's additions apart (CrashWatch_Details)
void TakeDetails(const char* text, std::string& what, CrashReportOutside& o)
{
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);)
    {
        if (line == "guest")
        {
            o.guest.assign(std::istreambuf_iterator<char>(in), {});
            return;
        }
        const size_t space = line.find(' ');
        if (space == std::string::npos) continue;
        const std::string key = line.substr(0, space), value = line.substr(space + 1);
        if (key == "what") what = value;
        else if (key == "gpu") g_gpuDescription = value;
        else if (key == "frame")
            if (const size_t at = value.find(' '); at != std::string::npos)
                o.names[(uintptr_t)std::strtoull(value.c_str(), nullptr, 16)] = value.substr(at + 1);
    }
}

// Writes the minidump, cleans it, and only then puts it into the report's folder. On a thread that is left alone
// when it takes too long: ending it could leave this process' own heap locked. It ends soon after the crashed
// program does (Watch)
struct DumpJob
{
    fs::path part, file;
    HANDLE process, thread = nullptr;
    Share* share;
    std::atomic<bool> late{ false }, done{ false };
} s_dump;

bool WriteDump(Share& s, HANDLE process, const fs::path& dir)
{
    s_dump.part = dir.parent_path() / (dir.filename().string() + ".part");   // (beside the folder: nothing in there is unfinished)
    s_dump.file = dir / "minidump.dmp";
    s_dump.process = process, s_dump.share = &s;
    s_dump.thread = CreateThread(nullptr, 0, [](void*) -> DWORD {
        DumpJob& j = s_dump;
        std::error_code ec;
        if (Platform_WriteMiniDumpOf(j.part, j.process, j.share->thread, j.share->pointers, j.share->context) && CrashReport_CleanDump(j.part, j.late) &&
            !j.done.exchange(true))   // (done first by the one who waits: too late)
            fs::rename(j.part, j.file, ec);
        else fs::remove(j.part, ec);
        return 0;
    }, nullptr, 0, nullptr);
    if (!s_dump.thread) return false;
    if (WaitForSingleObject(s_dump.thread, kDumpMs) != WAIT_OBJECT_0)
    {
        s_dump.late = true;
        if (!s_dump.done.exchange(true)) return false;
        WaitForSingleObject(s_dump.thread, INFINITE);   // (just being renamed)
    }
    std::error_code ec;
    return fs::exists(s_dump.file, ec);
}

void Report(Share& s, HANDLE process)
{
    Platform_ModulesOf(process);
    CrashReport_TakeState(s.state[s.half & 1]);
    CrashReportOutside about;
    ReadProcessMemory(process, s.framesPresented, &about.framesShown, sizeof(about.framesShown), nullptr);
    about.guest = "  (the program did not answer any more)\n";
    g_gpuDescription = "(the program did not answer any more)";
    std::string what = WhatOf(s);
    std::vector<void*> frames = ReadStack(process, s.thread, s.context);
    if (!s.hasException && frames.size() > 1) frames.erase(frames.begin());   // (the function that asked for this)
    CrashReport_SetHostFrames((uintptr_t)frames[0], frames.data() + 1, (int)frames.size() - 1);
    std::copy(frames.begin(), frames.end(), s.frames);
    s.frameCount = (LONG)frames.size();

    // 1. what there is without the program's help
    const fs::path dir = CrashReport_Begin("crash", what, about);
    Copy(s.reportDir, sizeof(s.reportDir), dir.string().c_str());
    // 2. the minidump
    const bool dumped = s.hasException && !dir.empty() && WriteDump(s, process, dir);
    // 3. what the program can add
    SetEvent(s_common.reported);
    const HANDLE either[] = { s_common.detailed, process };
    if (WaitForMultipleObjects(2, either, FALSE, kDetailsMs) == WAIT_OBJECT_0) TakeDetails(s.details, what, about);
    CrashReport_Finish(dir, "crash", what, about, dumped);
    CrashReport_SessionEnd();   // (its marker: the next start must not report this session again)
}

int Watch()
{
    const HANDLE either[] = { s_common.crashed, s_common.process };
    Share& s = *s_share;
    if (WaitForMultipleObjects(2, either, FALSE, INFINITE) == WAIT_OBJECT_0)
    {
        Report(s, s_common.process);
        TerminateProcess(s_common.process, s.hasException ? 2 : 3);
        if (s_dump.thread && WaitForSingleObject(s_dump.thread, 5000) == WAIT_OBJECT_0)   // (given up, but over now)
        {
            std::error_code ec;
            fs::remove(s_dump.part, ec);
        }
        if (!s.noBox && !CrashReport_Closing())
        {
            const std::string msg = s.reportDir[0] ? std::string(AppInfo::kName) + " has crashed. A crash report was written to " + s.reportDir +
                                                         "; it contains no game data and is safe to share."
                                                   : std::string(AppInfo::kName) + " has crashed. Details are in its log.";
            MessageBoxA(nullptr, msg.c_str(), AppInfo::kName, MB_ICONERROR);
        }
        return 0;
    }
    // ended: with an error of Windows' own (0xC...), so not by itself and not from the task manager? (Ctrl+C is one)
    DWORD code = 0;
    if (!GetExitCodeProcess(s_common.process, &code) || code < 0xC0000000u || code == (DWORD)STATUS_CONTROL_C_EXIT) return 0;
    CrashReport_TakeState(s.state[s.half & 1]);
    CrashReportOutside about;
    about.guest = "  (the program was gone)\n";
    g_gpuDescription = "(the program was gone)";
    const char* name = code == 0xC0000374u ? " (a damaged heap)" : code == 0xC0000409u ? " (it found itself damaged and stopped at once)" : "";
    const std::string what = std::format("the program ended with code {:08X}{}, without a word from its crash handler", code, name);
    const fs::path dir = CrashReport_Begin("crash", what, about);
    CrashReport_Finish(dir, "crash", what, about, false);
    CrashReport_SessionEnd();
    return 0;
}
}   // namespace

bool CrashWatch_Main(int argc, char** argv, int& code)
{
    if (argc != 3 || std::strcmp(argv[1], "--crash-watch") != 0) return false;
    code = 1;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    HANDLE* all[] = { &s_common.section, &s_common.process, &s_common.crashed, &s_common.reported, &s_common.detailed };
    char* at = argv[2];
    for (HANDLE* h : all)
    {
        *h = (HANDLE)(uintptr_t)std::strtoull(at, &at, 16);
        if (*at == ',') at++;
    }
    s_share = (Share*)MapViewOfFile(s_common.section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(Share));
    if (s_share && s_share->size == sizeof(Share)) code = Watch();
    return true;
}

bool CrashWatch_Start()
{
    if (s_share) return true;
    SECURITY_ATTRIBUTES inherit{ sizeof(inherit), nullptr, TRUE };
    Common c;
    c.section = CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, 0, sizeof(Share), nullptr);
    c.crashed = CreateEventW(&inherit, FALSE, FALSE, nullptr);
    c.reported = CreateEventW(&inherit, FALSE, FALSE, nullptr);
    c.detailed = CreateEventW(&inherit, FALSE, FALSE, nullptr);
    DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &c.process, 0, TRUE, DUPLICATE_SAME_ACCESS);
    auto* share = c.section ? (Share*)MapViewOfFile(c.section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(Share)) : nullptr;
    HANDLE list[] = { c.section, c.process, c.crashed, c.reported, c.detailed };
    PROCESS_INFORMATION pi{};
    DWORD error = GetLastError();
    if (share && std::all_of(std::begin(list), std::end(list), [](HANDLE h) { return h != nullptr; }))
    {
        share->size = sizeof(Share);
        share->framesPresented = &g_framesPresented;
        // only these handles: one end of the hub's pipe in the watcher would keep the hub waiting for the
        // game's last words after the game is gone
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        std::vector<char> room(bytes);
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)room.data();
        std::wstring exe = Platform_ExePath().wstring(), cmd = L"\"" + exe + L"\" --crash-watch ";
        for (HANDLE h : list) cmd += std::format(L"{:x},", (uintptr_t)h);
        if (InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &bytes))
        {
            if (UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list, sizeof(list), nullptr, nullptr))
                CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                               &si.StartupInfo, &pi);
            error = GetLastError();
            DeleteProcThreadAttributeList(si.lpAttributeList);
        }
    }
    // (inherited by the watcher; nothing else this program starts may get them)
    for (HANDLE h : list)
        if (h) SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);
    if (!pi.hProcess)
    {
        LOG_WARN("crash watch: not started (error {}): a crash report would be written by the program itself", error);
        if (share) UnmapViewOfFile(share);
        for (HANDLE h : list)
            if (h) CloseHandle(h);
        return false;
    }
    CloseHandle(pi.hThread);
    s_watcher = pi.hProcess;
    s_common = c;
    s_share = share;
    ShareState();
    return true;
}

void Platform_CrashState(const std::string& state)
{
    s_state = state;
    ShareState();
}

bool CrashWatch_Crashed(EXCEPTION_POINTERS* ep, const char* why, void (*details)())
{
    if (!s_share || WaitForSingleObject(s_watcher, 0) == WAIT_OBJECT_0) return false;
    static std::atomic<bool> taken{ false };
    while (taken.exchange(true)) Sleep(INFINITE);   // (a second thread's: the first one's report ends the program)
    Share& s = *s_share;
    s.thread = GetCurrentThreadId();
    s.noBox = g_noMessageBox;
    s.hasException = ep != nullptr;
    s.pointers = ep;
    if (ep)
    {
        s.record = *ep->ExceptionRecord;
        std::memcpy(&s.context, ep->ContextRecord, sizeof(CONTEXT));
    }
    else
        RtlCaptureContext(&s.context);
    Copy(s.why, sizeof(s.why), why);
    s_details = details;
    SetEvent(s_common.crashed);
    const HANDLE either[] = { s_common.reported, s_watcher };
    if (WaitForMultipleObjects(2, either, FALSE, kReportMs) != WAIT_OBJECT_0) return false;
    // the report is on disk: from here on nothing is lost when something hangs
    if (HANDLE t = CreateThread(nullptr, 4u << 20, DetailsThread, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr)) CloseHandle(t);
    WaitForSingleObject(s_watcher, kReportMs);   // (it ends this process)
    TerminateProcess(GetCurrentProcess(), ep ? 2 : 3);
    for (;;) Sleep(INFINITE);
}

int CrashWatch_Frames(void** out, int max)
{
    const int n = s_share ? std::min((int)s_share->frameCount, max) : 0;
    for (int i = 0; i < n; i++) out[i] = s_share->frames[i];
    return n;
}

std::string CrashWatch_ReportDir() { return s_share ? s_share->reportDir : ""; }

void CrashWatch_Details(const std::string& text)
{
    if (s_share) Copy(s_share->details, sizeof(s_share->details), text.c_str());
}

bool CrashWatch_IsDetailsThread() { return s_detailsThread.load() == GetCurrentThreadId(); }
void CrashWatch_DetailsDone() { SetEvent(s_common.detailed); }
