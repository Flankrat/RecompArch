// SPDX-License-Identifier: GPL-2.0-only
// Process, paths, time, threads and dialogs on Windows.
#include "../platform.h"
#include "../../log.h"
#include "../../crash_report.h"

#include <algorithm>
#include <windows.h>
#include <string>
#include <vector>
#include <mutex>
#include <thread>
#include <timeapi.h>

namespace fs = std::filesystem;

void Gamepad_StopRumble();

// ---------------------------------------------------------------- process
void Platform_Init(int, char**)
{
    // Keep full timer resolution and CPU speed even when the window is minimized or in
    // the background (Windows 11 power throttling would coarsen all waits to ~15.6 ms).
    PROCESS_POWER_THROTTLING_STATE pt{};
    pt.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    pt.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    pt.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &pt, sizeof(pt));
}

void Platform_RunGame(void (*game)())
{
    // the window has its own thread (gx/video.cpp); the game runs on the main thread,
    // whose stack is large (/STACK in CMakeLists.txt)
    game();
    Platform_ExitProcess(0);
}

// What a bug report needs to tell graphics problems apart: Wine/Proton (its D3D11 is DXVK
// or wined3d, its HLSL compiler vkd3d-shader) and which d3dcompiler DLL is loaded.
void Platform_LogHost()
{
    using WineVersionFn = const char*(__cdecl*)();
    if (auto wineVersion = (WineVersionFn)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version"))
        LOG_INFO("running under Wine {}", wineVersion());
    if (HMODULE dc = GetModuleHandleW(L"d3dcompiler_47.dll"))
    {
        wchar_t path[MAX_PATH];
        char utf8[MAX_PATH * 3];
        GetModuleFileNameW(dc, path, MAX_PATH);
        WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof(utf8), nullptr, nullptr);
        LOG_INFO("HLSL compiler: {}", utf8);
    }
}

// both are the program ending on purpose: no crash report for this session (crash_report.h)
void Platform_Terminate(int code)
{
    void NativeReport_Write();
    NativeReport_Write();   // (the session's last native_report.txt, native_report.h)
    CrashReport_SessionEnd();
    TerminateProcess(GetCurrentProcess(), (UINT)code);
    for (;;) {}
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
    ExitProcess((UINT)code);
}

void Platform_Restart(bool skipLauncher, bool terminate)
{
    std::wstring cmd = GetCommandLineW();
    if (skipLauncher && cmd.find(L"--skip-launcher") == std::wstring::npos) cmd += L" --skip-launcher";
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
    {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    else
        LOG_WARN("restart failed ({})", GetLastError());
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

static std::wstring Wide(const std::string& s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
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
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    Gamepad_StopRumble();
    Platform_ExitProcess(0);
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

PlatformChild* Platform_StartChild(const fs::path& exe, const std::vector<std::string>& args, const fs::path& workDir,
                                   const fs::path& log, std::string& error)
{
    std::wstring cmd = QuoteArg(exe.wstring());
    for (auto& a : args)   // in quotes only when needed (some programs read their command line themselves: the py launcher takes "-3" in quotes for a script name)
    {
        std::wstring w = Wide(a);
        cmd += L" " + (w.empty() || w.find_first_of(L" \t\"") != std::wstring::npos ? QuoteArg(w) : w);
    }
    // its output goes to the log (an inheritable handle the child writes to)
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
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
    BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                             workDir.c_str(), &si, &pi);
    DWORD err = GetLastError();
    CloseHandle(out);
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
    if (!ok)
    {
        CloseHandle(inWrite);
        CloseHandle(outRead);
        error = "cannot start " + exe.string() + " (error " + std::to_string(err) + ")";
        return nullptr;
    }
    // in a job, as Platform_StartChild: it ends with what it started, and with this program
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job && (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim)) ||
                !AssignProcessToJobObject(job, pi.hProcess)))
    {
        CloseHandle(job);
        job = nullptr;
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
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
}

std::vector<std::string> Platform_ParentLines()
{
    static std::once_flag once;
    std::call_once(once, [] {
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        if (in && in != INVALID_HANDLE_VALUE) std::thread(ReadLines, in, std::ref(s_parentMutex), std::ref(s_parentLines)).detach();
    });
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

bool Platform_ChildDone(PlatformChild* child, int& exitCode)
{
    if (WaitForSingleObject(child->process, 0) != WAIT_OBJECT_0) return false;
    DWORD code = 1;
    GetExitCodeProcess(child->process, &code);
    exitCode = (int)code;
    CloseHandle(child->process);
    if (child->job) CloseHandle(child->job);   // stops anything it left running
    if (child->in) CloseHandle(child->in);
    if (child->reader.joinable()) child->reader.join();   // (its output closed with it)
    if (child->out) CloseHandle(child->out);
    delete child;
    return true;
}

void Platform_ChildStop(PlatformChild* child)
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
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, inherit, 0, nullptr, workDir.c_str(), &si, &pi))
    {
        error = "cannot start " + exe.string() + " (error " + std::to_string(GetLastError()) + ")";
        return nullptr;
    }
    CloseHandle(pi.hThread);
    auto* c = new PlatformChild;
    c->process = pi.hProcess;
    c->job = nullptr;
    return c;
}

namespace
{
// EnumWindows: the visible top-level windows of one process
struct ProcessWindows { DWORD pid; std::vector<HWND> found; };
BOOL CALLBACK CollectWindow(HWND w, LPARAM p)
{
    auto* pw = (ProcessWindows*)p;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid == pw->pid && IsWindowVisible(w)) pw->found.push_back(w);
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
    return n && n < MAX_PATH ? fs::path(buf) : fs::path();
}

// ---------------------------------------------------------------- paths and files
fs::path Platform_ExeDir()
{
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return fs::path(buf).parent_path();
}

fs::path Platform_ExePath()
{
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return fs::path(buf);
}

fs::path Platform_UserDir() { return Platform_ExeDir(); }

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
    return user.empty() ? user : user / "Load" / "Textures";
}

bool Platform_ReplaceFile(const std::string& from, const std::string& to)
{
    return MoveFileExA(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

std::string Platform_UiFont()
{
    char dir[MAX_PATH];
    UINT n = GetWindowsDirectoryA(dir, MAX_PATH);
    std::string font = n ? std::string(dir, n) + "\\Fonts\\segoeui.ttf" : std::string();
    return !font.empty() && GetFileAttributesA(font.c_str()) != INVALID_FILE_ATTRIBUTES ? font : std::string();
}

std::vector<std::string> Platform_UiFallbackFonts()
{
    std::vector<std::string> fonts;
    char dir[MAX_PATH];
    UINT n = GetWindowsDirectoryA(dir, MAX_PATH);
    if (!n) return fonts;
    for (const char* file : { "msyh.ttc", "msjh.ttc", "YuGothM.ttc", "malgun.ttf", "seguisym.ttf" })
    {
        std::string path = std::string(dir, n) + "\\Fonts\\" + file;
        if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) fonts.push_back(path);
    }
    return fonts;
}

std::string Platform_Utf8(const wchar_t* s)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    std::string out(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), n, nullptr, nullptr);
    return out;
}

// ---------------------------------------------------------------- time
uint64_t Platform_TickMs() { return GetTickCount64(); }

uint64_t Platform_ThreadCpuNs()
{
    ULONG64 cycles = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles);   // (precise, unlike GetThreadTimes' scheduler ticks)
    return cycles / 3;
}

uint64_t Platform_PerfCounter()
{
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    return (uint64_t)q.QuadPart;
}

uint64_t Platform_PerfFrequency()
{
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return (uint64_t)f.QuadPart;
}

void Platform_SleepMs(uint32_t ms) { Sleep(ms); }

// ---------------------------------------------------------------- threads
void Thread_SetName(const char* name)
{
    wchar_t w[64];
    MultiByteToWideChar(CP_UTF8, 0, name, -1, w, 64);
    SetThreadDescription(GetCurrentThread(), w);
}

void Thread_SetPriority(ThreadPriority p)
{
    SetThreadPriority(GetCurrentThread(), p == ThreadPriority::TimeCritical ? THREAD_PRIORITY_TIME_CRITICAL : THREAD_PRIORITY_BELOW_NORMAL);
}

PlatformEvent::PlatformEvent() : impl(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}
PlatformEvent::~PlatformEvent() { CloseHandle(impl); }
void PlatformEvent::Set() { SetEvent(impl); }
void PlatformEvent::Wait(uint32_t ms) { WaitForSingleObject(impl, ms); }

// Waits use a high-resolution waitable timer: plain Sleep/WaitForSingleObject follow
// the system tick, which Windows 11 keeps at ~15.6 ms for minimized or throttled
// processes regardless of timeBeginPeriod. Late events made the game's audio replay
// stale buffers (stutter) and could delay VI interrupts.
static HANDLE s_hrTimer = nullptr;

void Platform_TimerThreadSetup()
{
    Thread_SetPriority(ThreadPriority::TimeCritical);
    timeBeginPeriod(1);
    s_hrTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!s_hrTimer) LOG_WARN("scheduler: no high-resolution timer, timing may be coarse");
}

void Platform_TimerWait(PlatformEvent& wake, uint64_t hns)
{
    if (s_hrTimer)
    {
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)hns;   // relative
        if (due.QuadPart > -1) due.QuadPart = -1;
        SetWaitableTimerEx(s_hrTimer, &due, 0, nullptr, nullptr, nullptr, 0);
        HANDLE hs[2] = { wake.impl, s_hrTimer };
        WaitForMultipleObjects(2, hs, FALSE, INFINITE);
        CancelWaitableTimer(s_hrTimer);
    }
    else
        WaitForSingleObject(wake.impl, (DWORD)std::max<uint64_t>(1, hns / 10000));
}

// ---------------------------------------------------------------- memory
void* Platform_AllocPages(size_t bytes) { return VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE); }

// ---------------------------------------------------------------- dialogs
static std::wstring Widen(const std::string& s)
{
    std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), (int)w.size());
    return w;
}

MsgResult Platform_MessageBox(const std::string& title, const std::string& text, MsgButtons buttons, MsgIcon icon)
{
    UINT type = buttons == MsgButtons::YesNoCancel ? MB_YESNOCANCEL : buttons == MsgButtons::OkCancel ? MB_OKCANCEL : MB_OK;
    type |= icon == MsgIcon::Error ? MB_ICONERROR : icon == MsgIcon::Question ? MB_ICONQUESTION : MB_ICONINFORMATION;
    switch (MessageBoxW(nullptr, Widen(text).c_str(), Widen(title).c_str(), type))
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
