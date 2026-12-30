// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch-Updater: installs an update the hub prepared (runtime/ui/updater.h), the way
// Dolphin's Updater does: it runs while the hub is closed, so no program file is in use.
//
//   RecompArch-Updater --dir <program folder> --pid <the hub's process id> [--finish]
//
// The hub has already downloaded and checked every changed file into <dir>/update/files/ and
// written <dir>/update/plan.txt, one line for each file:
//   put <path>     update/files/<path> replaces <path>
//   append <path>  update/files/<path> is added to the end of <path> (shader key lists,
//                  which grow as the player plays)
//   remove <path>  <path> is no longer in the release
// It starts a copy of this program (so the real one can be replaced too) and quits. This program
// waits for that, puts the files in place (runtime/update/apply.h: all of them or none, also when it
// is cut off in the middle), writes update/result.txt ("ok<TAB>version" or "failed<TAB>why") and
// starts the hub again. The log is updating/updater.log.
//
// --finish: only finish an update that was cut off. Started by hand in the program's folder, without
// anything, it does that too: the way out if the hub itself doesn't start.
#include "update/apply.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <thread>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace
{
fs::path g_dir;    // the program folder
fs::path g_self;   // this program
std::ofstream g_log;

void Log(const std::string& s)
{
    if (g_log) g_log << s << std::endl;
}
std::string U8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
void Sleep100() { std::this_thread::sleep_for(std::chrono::milliseconds(100)); }

// Test aids (tools/update_test): RECOMP_UPDATER_STOP=<n> ends this program after its n-th change on the disk, as if
// the PC had been switched off; RECOMP_UPDATER_FULL=1 acts as if the disk was full; RECOMP_UPDATER_QUIET=1: no message
bool TestAid(const char* name)
{
    const char* value = getenv(name);
    return value && *value;
}

void Say(const std::string& text)
{
    Log(text);
    if (TestAid("RECOMP_UPDATER_QUIET")) return;
#ifdef _WIN32
    MessageBoxW(nullptr, fs::path(std::u8string(text.begin(), text.end())).c_str(), L"RecompArch-Updater", MB_OK | MB_ICONINFORMATION);
#else
    fprintf(stderr, "%s\n", text.c_str());
#endif
}

// Waits (at most a minute) for the hub's process to end
void WaitForExit(long pid)
{
#ifdef _WIN32
    if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid))
    {
        if (WaitForSingleObject(h, 60000) != WAIT_OBJECT_0) Log("the hub didn't end within a minute: going on");
        CloseHandle(h);
    }
#else
    // (the hub on Linux starts this program in its own place: the same process, already gone)
    if ((pid_t)pid == getpid()) return;
    for (int i = 0; i < 600 && kill((pid_t)pid, 0) == 0; i++) Sleep100();
#endif
}

// Windows: a small window meanwhile, so that nobody starts the program again because nothing seems to happen. It
// takes no focus, and tests don't show it
class Notice
{
#ifdef _WIN32
public:
    Notice()
    {
        if (TestAid("RECOMP_UPDATER_QUIET") || TestAid("RECOMP_TEST_WINDOW")) return;
        m_thread = CreateThread(nullptr, 0, Show, nullptr, 0, &m_id);
    }
    ~Notice()
    {
        if (!m_thread) return;
        // (until its thread has a message queue)
        while (WaitForSingleObject(m_thread, 20) == WAIT_TIMEOUT) PostThreadMessageW(m_id, WM_QUIT, 0, 0);
        CloseHandle(m_thread);
    }

private:
    static DWORD WINAPI Show(void*)
    {
        const int w = 380, h = 110;
        const HWND window = CreateWindowExW(0, L"STATIC", L"RecompArch is being updated...", WS_CAPTION | SS_CENTER | SS_CENTERIMAGE, (GetSystemMetrics(SM_CXSCREEN) - w) / 2,
                                            (GetSystemMetrics(SM_CYSCREEN) - h) / 2, w, h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ShowWindow(window, SW_SHOWNOACTIVATE);
        UpdateWindow(window);
        for (MSG m; GetMessageW(&m, nullptr, 0, 0) > 0;) DispatchMessageW(&m);
        DestroyWindow(window);
        return 0;
    }
    HANDLE m_thread = nullptr;
    DWORD m_id = 0;
#endif
};

bool Start(const fs::path& exe)
{
#ifdef _WIN32
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    // (shown the way this program was asked to show: a hub started minimized comes back so)
    STARTUPINFOW own{ sizeof(own) };
    GetStartupInfoW(&own);
    STARTUPINFOW si{ sizeof(si) };
    si.dwFlags = own.dwFlags & STARTF_USESHOWWINDOW;
    si.wShowWindow = own.wShowWindow;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, g_dir.c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
#else
    if (access(exe.c_str(), X_OK) != 0) return false;
    const pid_t child = fork();
    if (child == 0)
    {
        setsid();   // (its own session: not ended with this program)
        if (chdir(g_dir.c_str()) != 0) _exit(1);
        execl(exe.c_str(), exe.c_str(), (char*)nullptr);
        _exit(1);
    }
    return child > 0;
#endif
}

int Run(long pid, bool finishOnly)
{
    using State = update::Lock::State;
    // (the hub that started this program holds the lock until it has ended, or another updater is at work)
    update::Lock lock;
    State state = lock.Take(g_dir, true);
    for (int i = 0; i < 700 && (state == State::Hub || state == State::Updater); i++)
    {
        Sleep100();
        state = lock.Take(g_dir, true);
    }
    if (state == State::Hub || state == State::Updater)
    {
        Say("Another RecompArch is installing an update here.");
        return 3;
    }
    g_log.open(g_dir / update::kOurFolder / "updater.log", finishOnly ? std::ios::app : std::ios::trunc);
    Log("RecompArch-Updater: " + U8(g_dir) + (finishOnly ? ", to finish an update" : ""));
    if (pid) WaitForExit(pid);
    std::optional<Notice> notice(std::in_place);

    static int changes = 0;
    static const int stop = TestAid("RECOMP_UPDATER_STOP") ? atoi(getenv("RECOMP_UPDATER_STOP")) : 0;
    if (stop)
        update::g_applyChanged = [] {
            if (++changes == stop) std::_Exit(9);
        };
    if (TestAid("RECOMP_UPDATER_FULL")) update::g_applyMayWrite = [] { return false; };

    update::Report o;
    if (state == State::Impossible) o.why = "cannot write to " + U8(g_dir);
    else o = update::Apply(g_dir, g_self, finishOnly, Log);
    const bool ok = o.result == update::Result::Installed;
    Log(ok ? "installed " + o.version : o.result == update::Result::Dropped ? "nothing to do" : "FAILED: " + o.why);

    // for the hub, and for v0.1.66 and before, which know only this
    std::error_code ec;
    fs::create_directories(g_dir / "update", ec);
    if (ok || o.result == update::Result::Unchanged || o.result == update::Result::PutBack)
        std::ofstream(g_dir / "update" / "result.txt", std::ios::binary | std::ios::trunc) << (ok ? "ok\t" + o.version : "failed\t" + o.why) << '\n';
    notice.reset();
    lock.Drop();   // (the hub mustn't take this program for one that is still at work)
#ifdef _WIN32
    const fs::path program = g_dir / (o.start.empty() ? "RecompArch.exe" : o.start);
#else
    const fs::path program = g_dir / (o.start.empty() ? "RecompArch" : o.start);
#endif
    if (!Start(program))
        Say("RecompArch can't be started (" + U8(program) + "). Download the release from its page and unpack it over this folder: "
            "your games, settings and saves stay.");
    return ok || o.result == update::Result::Dropped ? 0 : 1;
}

int Main(long pid, bool finishOnly)
{
    if (g_dir.empty())
    {
        // by hand: the update of the folder this program lies in
        g_dir = g_self.parent_path();
        if (g_dir.filename() == update::kOurFolder) g_dir = g_dir.parent_path();
        if (!update::JournalThere(g_dir))
        {
            Say("RecompArch starts this program when it installs an update. There is none to finish here.");
            return 2;
        }
        finishOnly = true;
    }
    return Run(pid, finishOnly);
}
}   // namespace

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    long pid = 0;
    bool finishOnly = false;
    for (int i = 1; i < argc; i++)
    {
        if (!wcscmp(argv[i], L"--finish")) finishOnly = true;
        else if (i + 1 < argc && !wcscmp(argv[i], L"--dir")) g_dir = argv[++i];
        else if (i + 1 < argc && !wcscmp(argv[i], L"--pid")) pid = wcstol(argv[++i], nullptr, 10);
    }
    std::wstring self(32768, L'\0');
    self.resize(GetModuleFileNameW(nullptr, self.data(), (DWORD)self.size()));
    g_self = self;
    return Main(pid, finishOnly);
}
#else
int main(int argc, char** argv)
{
    long pid = 0;
    bool finishOnly = false;
    for (int i = 1; i < argc; i++)
    {
        if (!strcmp(argv[i], "--finish")) finishOnly = true;
        else if (i + 1 < argc && !strcmp(argv[i], "--dir")) g_dir = argv[++i];
        else if (i + 1 < argc && !strcmp(argv[i], "--pid")) pid = strtol(argv[++i], nullptr, 10);
    }
    std::error_code ec;
#ifdef __linux__
    g_self = fs::read_symlink("/proc/self/exe", ec);
#else
    g_self = fs::absolute(argv[0], ec);
#endif
    return Main(pid, finishOnly);
}
#endif
