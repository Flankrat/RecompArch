// SPDX-License-Identifier: GPL-3.0-or-later
// Windows implementation of platform/platform.h: process start and end, restarting, child
// programs, paths, fonts, text conversion, clocks, threads, events, the scheduler's precise
// timer, page allocation and message boxes.
#include "../platform.h"
#include "../../log.h"
#include "../../crash_report.h"
#include "../../input/pad_ports.h"

#include <algorithm>
#include <atomic>
#include <windows.h>
#include <shellapi.h>   // CommandLineToArgvW
#include <string>
#include <vector>
#include <mutex>
#include <thread>
#include <processsnapshot.h>   // the list of this program's threads (ThreadsOfSnapshot)
#include <timeapi.h>   // timeBeginPeriod (winmm)
#include <tlhelp32.h>   // the list of all programs' threads (OwnThreads)

namespace fs = std::filesystem;

void Gamepad_StopRumble();   // platform/win32/input.cpp: no pad keeps shaking after we exit

static std::atomic<bool> s_listIsSlow{ false };   // (OwnThreads had to go through all programs' threads)
bool g_noThreadSnapshot = false;                  // (tests: as where Windows' snapshot isn't there)

// The numbers of this program's threads from a snapshot of it that holds nothing else. Empty: it can't be made. The functions are asked
// for by name: Windows has them since 8.1, Wine 10 has none of them and wouldn't start a program that is linked with them, and newer
// ones have some and refuse
static std::vector<DWORD> ThreadsOfSnapshot()
{
    std::vector<DWORD> ids;
    const HMODULE k = GetModuleHandleW(L"kernel32.dll");
    static const auto capture = (decltype(&PssCaptureSnapshot))GetProcAddress(k, "PssCaptureSnapshot");
    static const auto release = (decltype(&PssFreeSnapshot))GetProcAddress(k, "PssFreeSnapshot");
    static const auto begin = (decltype(&PssWalkMarkerCreate))GetProcAddress(k, "PssWalkMarkerCreate");
    static const auto end = (decltype(&PssWalkMarkerFree))GetProcAddress(k, "PssWalkMarkerFree");
    static const auto next = (decltype(&PssWalkSnapshot))GetProcAddress(k, "PssWalkSnapshot");
    HPSS list{};
    if (g_noThreadSnapshot || !capture || !release || !begin || !end || !next || capture(GetCurrentProcess(), PSS_CAPTURE_THREADS, 0, &list) != ERROR_SUCCESS) return ids;
    if (HPSSWALK place{}; begin(nullptr, &place) == ERROR_SUCCESS)
    {
        for (PSS_THREAD_ENTRY t{}; next(list, PSS_WALK_THREADS, place, &t, sizeof(t)) == ERROR_SUCCESS;) ids.push_back(t.ThreadId);
        end(place);
    }
    release(GetCurrentProcess(), list);
    return ids;
}

// The numbers of this program's threads
static std::vector<DWORD> OwnThreads()
{
    std::vector<DWORD> ids = ThreadsOfSnapshot();
    if (!ids.empty()) return ids;          // (this thread at least is always there)
    // Where that isn't possible: the threads of all programs, gone through for ours. A hundred times slower on a PC with 7,000 threads
    s_listIsSlow = true;
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (all == INVALID_HANDLE_VALUE) return ids;
    THREADENTRY32 t{ sizeof(t) };
    for (BOOL more = Thread32First(all, &t); more; more = Thread32Next(all, &t))
        if (t.th32OwnerProcessID == GetCurrentProcessId()) ids.push_back(t.th32ThreadID);
    CloseHandle(all);
    return ids;
}

// This program's threads at or below a priority become normal ones, once through all of them. Whether there was one
static bool RaiseThreads(int upTo)
{
    bool raised = false;
    for (const DWORD id : OwnThreads())
    {
        const HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION | THREAD_SET_INFORMATION, FALSE, id);   // (Wine wants the whole right to set)
        if (!h) continue;
        if (GetThreadPriority(h) <= upTo && SetThreadPriority(h, THREAD_PRIORITY_NORMAL)) raised = true;
        CloseHandle(h);
    }
    return raised;
}

// While the program runs: no thread of its own stays at idle priority. A thread that begins or ends holds Windows' lock for loading
// libraries for a moment, and on a full computer one of idle priority gets no processor for that moment, for seconds or for good.
// NVIDIA's driver begins a dozen of them with the graphics card: whatever loaded a library then stood still (a Wii U game's start took
// up to a minute, and a film in the middle of a game could stop it). Ours that are below normal on purpose stay so.
// It has to look again and again, because the driver doesn't say when it begins one: ten times a second in the first half minute, when
// nearly all of them begin, then once a second (and only that where the list is slow to get).
static void WatchIdleThreads()
{
    std::thread([] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        for (int n = 0;; n++)
        {
            RaiseThreads(THREAD_PRIORITY_IDLE);
            Sleep(n < 300 && !s_listIsSlow ? 100 : 1000);
        }
    }).detach();
}

void Platform_Init(int, char**)
{
    WatchIdleThreads();   // (first: once it runs, no other thread can keep it from beginning)
    // ask Windows not to slow this process down to save power: neither its execution speed
    // (efficiency mode) nor its timer resolution (coarse timers while minimised)
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    state.StateMask = 0;   // 0 for both: throttling off
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
    // (the arguments aren't needed: a restart takes the command line from GetCommandLineW)
}

void Platform_RunGame(void (*game)())
{
    // straight on this thread: the main thread gets a big stack from the linker (/STACK in
    // CMakeLists.txt), and the window has a thread of its own
    game();
    Platform_ExitProcess(0);
}

void Platform_LogHost()
{
    // Wine's ntdll has an extra export that tells its version
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        if (FARPROC p = GetProcAddress(ntdll, "wine_get_version"))
            LOG_INFO("running on Wine {}", reinterpret_cast<const char* (*)()>(reinterpret_cast<void*>(p))());
    // which HLSL compiler DLL got loaded (the system's or one shipped next to the program)
    if (HMODULE d3dc = GetModuleHandleW(L"d3dcompiler_47.dll"))
    {
        wchar_t path[MAX_PATH * 2];
        if (GetModuleFileNameW(d3dc, path, MAX_PATH * 2)) LOG_INFO("HLSL compiler loaded from {}", Platform_Utf8(path));
    }
}

static std::atomic<bool> s_ending{ false };   // the program ends: no thread makes itself slower any more (Thread_SetPriority)

// Before the program ends: each of its threads below normal priority becomes a normal one. A process is gone only when each of its threads
// has run once more to end itself, and on a full computer one below normal gets no processor for seconds. NVIDIA's D3D11 driver keeps one of
// idle priority, and our own that build shaders are below normal (gx/renderer.cpp): the game had saved and ended, and its process was still
// there 5 s later. Looked through again until none is left, because one can be made meanwhile
static void RaiseSlowThreads()
{
    s_ending = true;
    for (int pass = 0; pass < 10 && RaiseThreads(THREAD_PRIORITY_BELOW_NORMAL); pass++) {}
}

// both are the program ending on purpose: no crash report for this session (crash_report.h)
void Platform_Terminate(int code)
{
    void NativeReport_Write();
    NativeReport_Write();   // (the session's last native_report.txt, native_report.h)
    CrashReport_SessionEnd();
    RaiseSlowThreads();
    // kill the process outright (no DLL detach, no static destructors); TerminateProcess
    // returns before the process is gone, so wait here until it is
    TerminateProcess(GetCurrentProcess(), (UINT)code);
    for (;;) Sleep(INFINITE);
}

void Platform_OpenConsole()
{
    // the terminal it was started from, else a console of its own; stdout / stderr go there
    // (unless whoever started it redirected them: then they already go somewhere)
    if (GetStdHandle(STD_OUTPUT_HANDLE) && GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) != FILE_TYPE_UNKNOWN) return;
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) AllocConsole();
    FILE* f = nullptr;
    freopen_s(&f, "CONOUT$", "w", stdout);
    freopen_s(&f, "CONOUT$", "w", stderr);
}

void Platform_ExitProcess(int code)
{
    void NativeReport_Write();
    NativeReport_Write();   // (the session's last native_report.txt, native_report.h)
    CrashReport_SessionEnd();
    RaiseSlowThreads();
    ExitProcess((UINT)code);   // the orderly way out
}

static std::wstring QuoteArg(const std::wstring& a);

void Platform_Restart(bool skipLauncher, bool terminate)
{
    // the same command line this process got, plus --skip-launcher if asked for and missing, and with
    // the controllers' numbers as they are now (every controller stays the player it is)
    std::vector<std::wstring> args;
    int count = 0;
    if (wchar_t** list = CommandLineToArgvW(GetCommandLineW(), &count))
    {
        args.assign(list, list + count);
        LocalFree(list);
    }
    if (skipLauncher && std::find(args.begin(), args.end(), L"--skip-launcher") == args.end()) args.push_back(L"--skip-launcher");
    PadPorts_IntoArgs(args);
    std::wstring cmd;
    for (const std::wstring& a : args) cmd += (cmd.empty() ? L"" : L" ") + QuoteArg(a);
    std::wstring exe = Platform_ExePath().wstring();
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
    {
        // the new process runs on its own; we don't need its handles
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    else
        LOG_WARN("restart: could not start the program again (error {})", GetLastError());
    Gamepad_StopRumble();
    if (terminate) Platform_Terminate(0);
    Platform_ExitProcess(0);
}

// One argument quoted for CommandLineToArgvW (what the C runtime's argv follows): in quotes,
// with the backslashes before a quote and at the end doubled and the quote escaped.
static std::wstring QuoteArg(const std::wstring& a)
{
    std::wstring q = L"\"";
    size_t slashes = 0;
    for (wchar_t c : a)
    {
        if (c == L'\\') { slashes++; continue; }
        q.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        q += c;
    }
    q.append(slashes * 2, L'\\');
    return q + L"\"";
}

// UTF-8 text to the UTF-16 that the Win32 "W" functions take
static std::wstring Wide(const std::string& s)
{
    if (s.empty()) return {};
    // first ask for the length, then convert into a string of that size
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n > 0 ? n : 0, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

bool Platform_ExecProgram(const fs::path& exe, const std::vector<std::string>& args, const fs::path& workDir,
                          std::string& error)
{
    std::wstring cmd = QuoteArg(exe.wstring());
    for (auto& a : args) cmd += L" " + QuoteArg(Wide(a));
    // (it shows the way this program was asked to show: started minimized, it is too)
    STARTUPINFOW own{ sizeof(own) };
    GetStartupInfoW(&own);
    STARTUPINFOW si{ sizeof(si) };
    si.dwFlags = own.dwFlags & STARTF_USESHOWWINDOW;
    si.wShowWindow = own.wShowWindow;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, workDir.c_str(), &si, &pi))
    {
        error = "cannot start " + exe.string() + " (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    // it runs on its own now; this process doesn't keep its handles
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    Gamepad_StopRumble();
    Platform_ExitProcess(0);   // the other program takes over from here
}

struct PlatformChild
{
    HANDLE process, job;
    // a piped child (Platform_StartChildPiped): its input, its output read by a thread
    HANDLE in = nullptr, out = nullptr;
    std::thread reader;
    std::mutex m;
    std::vector<std::string> lines;
};

// Reads a pipe into lines until it closes (the other end exited)
static void ReadLines(HANDLE h, std::mutex& m, std::vector<std::string>& lines)
{
    std::string part;
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0)
    {
        part.append(buf, n);
        size_t nl;
        std::lock_guard g(m);
        while ((nl = part.find('\n')) != std::string::npos)
        {
            std::string line = part.substr(0, nl);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(std::move(line));
            part.erase(0, nl + 1);
        }
    }
}

// CreateProcessW with inheritance gives the new program every inheritable handle this one has at that
// moment, also those another thread has just made for a program of its own. A compiler started while a
// game starts would keep the game's output pipe open, and the hub would wait for that compiler at the
// game's end (Platform_ChildDone). So from making such handles until they are closed again: one at a time.
static std::mutex s_inheriting;

PlatformChild* Platform_StartChild(const fs::path& exe, const std::vector<std::string>& args, const fs::path& workDir,
                                   const fs::path& log, std::string& error, ChildPriority priority)
{
    std::wstring cmd = QuoteArg(exe.wstring());
    for (auto& a : args)   // in quotes only when needed (some programs read their command line themselves: the py launcher takes "-3" in quotes for a script name)
    {
        std::wstring w = Wide(a);
        cmd += L" " + (w.empty() || w.find_first_of(L" \t\"") != std::wstring::npos ? QuoteArg(w) : w);
    }
    // its output goes to the log (an inheritable handle the child writes to)
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    std::unique_lock inheriting(s_inheriting);
    HANDLE out = CreateFileW(log.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE)
    {
        error = "cannot write " + log.string() + " (error " + std::to_string(GetLastError()) + ")";
        return nullptr;
    }
    STARTUPINFOW si{ sizeof(si) };
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nullptr;
    si.hStdOutput = out;
    si.hStdError = out;
    PROCESS_INFORMATION pi{};
    // no window; suspended until it is in the job, so nothing it starts escapes the job
    // (Low: what a process of this class starts gets it too, as long as it doesn't ask for another)
    const DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | (priority == ChildPriority::Low ? BELOW_NORMAL_PRIORITY_CLASS : 0);
    BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, flags, nullptr, workDir.c_str(), &si, &pi);
    DWORD err = GetLastError();
    CloseHandle(out);
    inheriting.unlock();
    if (!ok)
    {
        error = "cannot start " + exe.string() + " (error " + std::to_string(err) + ")";
        return nullptr;
    }
    // the job: stopping it stops the program and everything it started (the compilers); also
    // when this program ends, since the job closes with it
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job && (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim)) ||
                !AssignProcessToJobObject(job, pi.hProcess)))
    {
        CloseHandle(job);   // runs anyway, just without stopping its children with it
        job = nullptr;
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    auto* c = new PlatformChild;
    c->process = pi.hProcess;
    c->job = job;
    return c;
}

PlatformChild* Platform_StartChildPiped(const fs::path& exe, const std::vector<std::string>& args, const fs::path& workDir,
                                        std::string& error)
{
    std::wstring cmd = QuoteArg(exe.wstring());
    for (auto& a : args) cmd += L" " + QuoteArg(Wide(a));
    // two pipes; the child's ends inheritable, ours not
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    HANDLE inRead = nullptr, inWrite = nullptr, outRead = nullptr, outWrite = nullptr;
    std::unique_lock inheriting(s_inheriting);
    if (!CreatePipe(&inRead, &inWrite, &sa, 0) || !CreatePipe(&outRead, &outWrite, &sa, 1 << 16))
    {
        error = "cannot make pipes (error " + std::to_string(GetLastError()) + ")";
        return nullptr;
    }
    SetHandleInformation(inWrite, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{ sizeof(si) };
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = inRead;
    si.hStdOutput = outWrite;
    si.hStdError = outWrite;
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr, workDir.c_str(), &si,
                             &pi);
    DWORD err = GetLastError();
    CloseHandle(inRead);    // (the child has them now; ours closed so its exit ends our reads)
    CloseHandle(outWrite);
    inheriting.unlock();
    if (!ok)
    {
        CloseHandle(inWrite);
        CloseHandle(outRead);
        error = "cannot start " + exe.string() + " (error " + std::to_string(err) + ")";
        return nullptr;
    }
    // in a job, as Platform_StartChild, so that stopping it stops what it started. But the job doesn't
    // end it when this program goes: a hub that crashes would take the game's unsaved progress along.
    // The game sees its input end then, saves and ends itself (hub_link.cpp, Platform_ParentGone).
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job && !AssignProcessToJobObject(job, pi.hProcess))
    {
        CloseHandle(job);
        job = nullptr;
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);   // only the process handle is kept
    auto* c = new PlatformChild;
    c->process = pi.hProcess;
    c->job = job;
    c->in = inWrite;
    c->out = outRead;
    c->reader = std::thread(ReadLines, outRead, std::ref(c->m), std::ref(c->lines));
    return c;
}

bool Platform_ChildSend(PlatformChild* child, const std::string& line)
{
    if (!child->in) return false;
    std::string l = line + "\n";
    DWORD n = 0;
    return WriteFile(child->in, l.data(), (DWORD)l.size(), &n, nullptr) && n == l.size();
}

std::vector<std::string> Platform_ChildLines(PlatformChild* child)
{
    std::lock_guard g(child->m);
    std::vector<std::string> out;
    out.swap(child->lines);
    return out;
}

namespace
{
std::mutex s_parentMutex;
std::vector<std::string> s_parentLines;
std::atomic<bool> s_parentGone{ false };
}

bool Platform_ParentGone() { return s_parentGone; }

void Platform_ParentListen()
{
    static std::once_flag once;
    std::call_once(once, [] {
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        if (!in || in == INVALID_HANDLE_VALUE) return;
        std::thread([in] {
            const bool pipe = GetFileType(in) == FILE_TYPE_PIPE;
            ReadLines(in, s_parentMutex, s_parentLines);
            if (pipe) s_parentGone = true;
        }).detach();
    });
}

std::vector<std::string> Platform_ParentLines()
{
    Platform_ParentListen();
    std::lock_guard g(s_parentMutex);
    std::vector<std::string> out;
    out.swap(s_parentLines);
    return out;
}

void Platform_ParentSend(const std::string& line)
{
    // through the C runtime's stdout, as the log's lines go (log.cpp): each fprintf is one
    // locked write there, so a status line never lands in the middle of a log line
    fprintf(stdout, "%s\n", line.c_str());
    fflush(stdout);
}

bool Platform_ChildDone(PlatformChild* child, int& exitCode, std::vector<std::string>* rest)
{
    if (WaitForSingleObject(child->process, 0) != WAIT_OBJECT_0) return false;
    DWORD code = 1;
    GetExitCodeProcess(child->process, &code);
    exitCode = (int)code;
    CloseHandle(child->process);
    if (child->job)
    {
        TerminateJobObject(child->job, 1);   // stops anything it left running
        CloseHandle(child->job);
    }
    if (child->in) CloseHandle(child->in);
    if (child->reader.joinable()) child->reader.join();   // (its output closed with it)
    if (child->out) CloseHandle(child->out);
    if (rest) *rest = std::move(child->lines);   // (the reader has ended: nobody else has them)
    delete child;
    return true;
}

void Platform_ChildStop(PlatformChild* child, bool)   // (always at once here)
{
    if (child->job) TerminateJobObject(child->job, 1);
    else TerminateProcess(child->process, 1);
}

PlatformChild* Platform_StartProgram(const fs::path& exe, const std::vector<std::string>& args, const fs::path& workDir,
                                     const std::string& envName, const std::string& envValue, bool inheritOutput,
                                     std::string& error)
{
    std::wstring cmd = QuoteArg(exe.wstring());
    for (auto& a : args) cmd += L" " + QuoteArg(Wide(a));
    // the variable goes into this process's environment, which the program gets a copy of
    SetEnvironmentVariableW(Wide(envName).c_str(), Wide(envValue).c_str());
    STARTUPINFOW own{ sizeof(own) };
    GetStartupInfoW(&own);
    STARTUPINFOW si{ sizeof(si) };
    si.dwFlags = own.dwFlags & STARTF_USESHOWWINDOW;   // (started minimized: so is it)
    si.wShowWindow = own.wShowWindow;
    BOOL inherit = FALSE;
    if (inheritOutput)
    {
        // our output and error output, when they are inheritable (a test redirected them)
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE), err = GetStdHandle(STD_ERROR_HANDLE);
        DWORD f = 0;
        if (out && out != INVALID_HANDLE_VALUE && GetHandleInformation(out, &f) && (f & HANDLE_FLAG_INHERIT))
        {
            si.dwFlags |= STARTF_USESTDHANDLES;
            si.hStdOutput = out;
            si.hStdError = err && err != INVALID_HANDLE_VALUE ? err : out;
            inherit = TRUE;
        }
    }
    PROCESS_INFORMATION pi{};
    std::unique_lock inheriting(s_inheriting);
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, inherit, 0, nullptr, workDir.c_str(), &si, &pi))
    {
        error = "cannot start " + exe.string() + " (error " + std::to_string(GetLastError()) + ")";
        return nullptr;
    }
    CloseHandle(pi.hThread);   // only the process handle is kept
    auto* c = new PlatformChild;
    c->process = pi.hProcess;
    c->job = nullptr;
    return c;
}

namespace
{
// EnumWindows: the visible top-level windows of one process (hidden: its hidden ones with a
// caption instead, the kind a program's main window is; not the helper windows Windows and
// libraries make, e.g. for the IME)
struct ProcessWindows { DWORD pid; std::vector<HWND> found; bool hidden = false; };
BOOL CALLBACK CollectWindow(HWND w, LPARAM p)
{
    auto* pw = (ProcessWindows*)p;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid != pw->pid) return TRUE;
    bool visible = IsWindowVisible(w) != FALSE;
    bool captioned = (GetWindowLongPtrW(w, GWL_STYLE) & WS_CAPTION) == WS_CAPTION;
    if (pw->hidden ? !visible && captioned : visible) pw->found.push_back(w);
    return TRUE;
}
}   // namespace

bool Platform_ChildInFront(PlatformChild* child)
{
    HWND front = GetForegroundWindow();
    DWORD pid = 0;
    if (front) GetWindowThreadProcessId(front, &pid);
    return pid != 0 && pid == GetProcessId(child->process);
}

void Platform_ChildClose(PlatformChild* child)
{
    ProcessWindows pw{ GetProcessId(child->process), {} };
    EnumWindows(CollectWindow, (LPARAM)&pw);
    // none shown: it draws inside the hub's window (its own window is kept hidden then) and its
    // close button is that window's
    if (pw.found.empty())
    {
        pw.hidden = true;
        EnumWindows(CollectWindow, (LPARAM)&pw);
    }
    for (HWND w : pw.found) PostMessageW(w, WM_CLOSE, 0, 0);
}

void* Platform_SharedMemoryCreate(size_t size, std::string& name, std::string& error)
{
    // a name only this process uses; "Local\": this sign-in session's own
    name = "Local\\RecompArch-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64());
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, (DWORD)size, Wide(name).c_str());
    if (!h)
    {
        error = "cannot make shared memory (error " + std::to_string(GetLastError()) + ")";
        return nullptr;
    }
    void* p = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, size);
    if (!p)
    {
        error = "cannot map shared memory (error " + std::to_string(GetLastError()) + ")";
        CloseHandle(h);
        return nullptr;
    }
    // (h stays open: the block lives as long as this program; a new mapping is zeroed)
    return p;
}

fs::path Platform_FindProgram(const std::string& name)
{
    std::wstring w = Wide(name);
    wchar_t buf[MAX_PATH];
    DWORD n = SearchPathW(nullptr, w.c_str(), L".exe", MAX_PATH, buf, nullptr);
    // 0: not found; MAX_PATH or more: the buffer was too small (n is then the size needed)
    if (n == 0 || n >= MAX_PATH) return {};
    return fs::path(buf);
}

fs::path Platform_ExeDir()
{
    return Platform_ExePath().parent_path();
}

fs::path Platform_ExePath()
{
    // GetModuleFileNameW cuts the path short when the buffer is too small: grow it until it fits
    std::wstring buf(MAX_PATH, L'\0');
    for (;;)
    {
        DWORD n = GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
        if (n == 0) return {};
        if (n < buf.size())
        {
            buf.resize(n);
            return fs::path(buf);
        }
        buf.resize(buf.size() * 2);
    }
}

// on Windows everything the program writes goes next to it
fs::path Platform_UserDir()
{
    return Platform_ExeDir();
}

// Dolphin's own order (UICommon::SetUserDirectory): the folder set in the registry
// (HKCU\Software\Dolphin Emulator, UserConfigPath), else Documents\Dolphin Emulator if it exists
// (the old default), else %APPDATA%\Dolphin Emulator (the default for new installs). A portable
// Dolphin (portable.txt next to its exe) can't be found from here.
fs::path Platform_DolphinUserDir()
{
    wchar_t buf[MAX_PATH * 2];
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Dolphin Emulator", L"UserConfigPath", RRF_RT_REG_SZ, nullptr, buf,
                     &size) == ERROR_SUCCESS && buf[0])
        return fs::path(buf);
    std::error_code ec;
    if (const char* up = getenv("USERPROFILE"))
        if (fs::path docs = fs::path(up) / "Documents" / "Dolphin Emulator"; fs::is_directory(docs, ec)) return docs;
    if (const char* app = getenv("APPDATA")) return fs::path(app) / "Dolphin Emulator";
    return {};
}

fs::path Platform_DolphinTextureDir()
{
    fs::path user = Platform_DolphinUserDir();
    // custom textures live in <user folder>\Load\Textures
    if (user.empty()) return {};
    return user / "Load" / "Textures";
}

bool Platform_ReplaceFile(const std::string& from, const std::string& to)
{
    // a rename that overwrites the target in one step
    return MoveFileExA(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

// The system's font folder (<Windows folder>\Fonts), or empty when Windows won't say
static fs::path FontsDir()
{
    wchar_t win[MAX_PATH];
    UINT n = GetWindowsDirectoryW(win, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    return fs::path(win) / "Fonts";
}

std::string Platform_UiFont()
{
    // Segoe UI, Windows' own interface font, when it is installed
    fs::path dir = FontsDir();
    if (dir.empty()) return {};
    std::error_code ec;
    fs::path font = dir / "segoeui.ttf";
    return fs::exists(font, ec) ? Platform_Utf8(font.c_str()) : std::string();
}

std::vector<std::string> Platform_UiFallbackFonts()
{
    // Chinese (simplified, traditional), Japanese, Korean and a symbol font, as far as present
    std::vector<std::string> fonts;
    fs::path dir = FontsDir();
    if (dir.empty()) return fonts;
    std::error_code ec;
    for (const char* name : { "msyh.ttc", "msjh.ttc", "YuGothM.ttc", "malgun.ttf", "seguisym.ttf" })
        if (fs::path f = dir / name; fs::exists(f, ec)) fonts.push_back(Platform_Utf8(f.c_str()));
    return fonts;
}

std::string Platform_Utf8(const wchar_t* s)
{
    if (!s || !*s) return {};
    // first the length (with the terminating null), then the conversion itself
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), n, nullptr, nullptr);   // (the null lands in the string's own terminator)
    return out;
}

// ---------------------------------------------------------------- time

uint64_t Platform_TickMs()
{
    return GetTickCount64();
}

uint64_t Platform_ThreadCpuNs()
{
    ULONG64 cycles = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles);   // (precise, unlike GetThreadTimes' scheduler ticks)
    // cycles to nanoseconds, taking the processor to run at 3 GHz (an estimate: the real
    // clock speed isn't known and changes)
    return cycles / 3;
}

uint64_t Platform_PerfCounter()
{
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (uint64_t)c.QuadPart;
}

uint64_t Platform_PerfFrequency()
{
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return (uint64_t)f.QuadPart;
}

void Platform_SleepMs(uint32_t ms)
{
    Sleep(ms);
}

// ---------------------------------------------------------------- threads

void Thread_SetName(const char* name)
{
    // the name debuggers and crash dumps show for this thread (kept to 63 characters)
    std::wstring w = Wide(name ? name : "");
    if (w.size() > 63) w.resize(63);
    SetThreadDescription(GetCurrentThread(), w.c_str());
}

void Thread_SetPriority(ThreadPriority p)
{
    if (s_ending && p != ThreadPriority::TimeCritical) return;   // (RaiseSlowThreads)
    SetThreadPriority(GetCurrentThread(),
                      p == ThreadPriority::TimeCritical ? THREAD_PRIORITY_TIME_CRITICAL : THREAD_PRIORITY_BELOW_NORMAL);
}

// an auto-reset event, not signalled at first: each Set releases one Wait
PlatformEvent::PlatformEvent() : impl(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}

PlatformEvent::~PlatformEvent()
{
    if (impl) CloseHandle((HANDLE)impl);
}

void PlatformEvent::Set()
{
    SetEvent((HANDLE)impl);
}

void PlatformEvent::Wait(uint32_t ms)
{
    WaitForSingleObject((HANDLE)impl, ms);   // (0xFFFFFFFF is INFINITE: no time limit)
}

// The scheduler's timer thread sleeps on a high-resolution waitable timer instead of an
// ordinary timed wait. An ordinary wait only ends on a system timer tick, and Windows 11 can
// stretch that tick to about 15.6 ms when the process is minimised or throttled; waking that
// late made the audio stutter and the video interrupts arrive late. The high-resolution timer
// fires on time whatever the tick is.
static HANDLE s_schedTimer = nullptr;

void Platform_TimerThreadSetup()
{
    Thread_SetPriority(ThreadPriority::TimeCritical);
    timeBeginPeriod(1);   // 1 ms system tick for whatever still waits the ordinary way
    s_schedTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!s_schedTimer)
        LOG_WARN("no high-resolution timer on this system (error {}); the scheduler's waits may wake late", GetLastError());
}

void Platform_TimerWait(PlatformEvent& wake, uint64_t hns)
{
    if (s_schedTimer)
    {
        // a negative due time is relative to now; it must be below zero (0 would be absolute)
        LARGE_INTEGER due;
        due.QuadPart = hns > (uint64_t)INT64_MAX ? INT64_MIN + 1 : -(LONGLONG)hns;
        if (due.QuadPart > -1) due.QuadPart = -1;
        SetWaitableTimerEx(s_schedTimer, &due, 0, nullptr, nullptr, nullptr, 0);
        // wake up on whichever comes first: the event or the timer
        HANDLE both[2] = { (HANDLE)wake.impl, s_schedTimer };
        WaitForMultipleObjects(2, both, FALSE, INFINITE);
        CancelWaitableTimer(s_schedTimer);
    }
    else
    {
        // no precise timer: a timed wait in whole milliseconds, at least 1
        uint64_t ms = std::max<uint64_t>(1, hns / 10000);
        WaitForSingleObject((HANDLE)wake.impl, (DWORD)std::min<uint64_t>(ms, INFINITE - 1));
    }
}

// ---------------------------------------------------------------- memory

void* Platform_AllocPages(size_t bytes)
{
    // committed pages come zeroed and page-aligned
    return VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
}

// ---------------------------------------------------------------- dialogs
// (the text goes through Wide(), above)

MsgResult Platform_MessageBox(const std::string& title, const std::string& text, MsgButtons buttons, MsgIcon icon)
{
    // the buttons and the icon asked for
    UINT type = buttons == MsgButtons::YesNoCancel ? MB_YESNOCANCEL : buttons == MsgButtons::OkCancel ? MB_OKCANCEL : MB_OK;
    type |= icon == MsgIcon::Error ? MB_ICONERROR : icon == MsgIcon::Question ? MB_ICONQUESTION : MB_ICONINFORMATION;
    int r = MessageBoxW(nullptr, Wide(text).c_str(), Wide(title).c_str(), type);
    // closing the box any other way counts as Cancel
    switch (r)
    {
    case IDOK: return MsgResult::Ok;
    case IDYES: return MsgResult::Yes;
    case IDNO: return MsgResult::No;
    default: return MsgResult::Cancel;
    }
}

void Platform_ErrorBox(const std::string& title, const std::string& text)
{
    MessageBoxA(nullptr, text.c_str(), title.c_str(), MB_ICONERROR);
}
