// SPDX-License-Identifier: GPL-3.0-or-later
// A game whose hub is gone (hub_gone.h).
#include "hub_gone.h"
#include "log.h"
#include "platform/platform.h"

#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

uint32_t g_hubGoneLimitMs = 10'000;

namespace
{
const char* const kLockName = ".ending-without-hub";
std::mutex s_lock;   // (held for a moment only, never while something is waited for)
fs::path s_folder;
std::vector<SaveGate*> s_gates{ &g_saveGate };
std::atomic<bool (*)()> s_busy{ nullptr };

// Holds the lock until the program is gone: the system lets go of it then, however the program ended. Shared: a second game
// without its hub can hold it as well. False: not now (somebody looks at it just now), or there is no folder yet
bool Hold()
{
    fs::path file;
    {
        std::lock_guard g(s_lock);
        if (s_folder.empty()) return false;
        file = s_folder / kLockName;
    }
#ifdef _WIN32
    // (the file goes with its last handle)
    return CreateFileW(file.c_str(), GENERIC_READ | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                       FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr) != INVALID_HANDLE_VALUE;
#else
    const int fd = ::open(file.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    struct stat mine, there;
    // (HubGone_WaitForLast removes a file nobody holds: a lock on one that has no name any more is worth nothing)
    if (!flock(fd, LOCK_SH | LOCK_NB) && !fstat(fd, &mine) && !stat(file.c_str(), &there) && mine.st_ino == there.st_ino && mine.st_dev == there.st_dev)
        return true;
    ::close(fd);
    return false;
#endif
}

bool Held(const fs::path& folder)
{
    const fs::path file = folder / kLockName;
#ifdef _WIN32
    const HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        const DWORD e = GetLastError();
        return e == ERROR_SHARING_VIOLATION || e == ERROR_ACCESS_DENIED || e == ERROR_DELETE_PENDING;   // (the last two: it is just going)
    }
    CloseHandle(h);
    return false;
#else
    const int fd = ::open(file.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    const bool held = flock(fd, LOCK_EX | LOCK_NB) && errno == EWOULDBLOCK;
    if (!held) ::unlink(file.c_str());
    ::close(fd);
    return held;
#endif
}

// Nothing here may wait for a lock that a thread which hangs can have: no log, nothing of the game's
void Watch()
{
    while (!Platform_ParentGone()) std::this_thread::sleep_for(milliseconds(50));
    const auto until = Clock::now() + milliseconds(g_hubGoneLimitMs);
    for (bool held = false; Clock::now() < until; std::this_thread::sleep_for(milliseconds(20)))
        held = held || Hold();
    HubGone_FinishSaves();
    // the orderly way (the log's last line, no crash report for this session) on a thread of its own: it may hang too
    std::thread([] {
        LOG_WARN("hub: the hub has gone and the game doesn't end; the program ends without it, after the saves that were under way. Progress since then is lost");
        Platform_Terminate(0);
    }).detach();
    std::this_thread::sleep_for(std::chrono::seconds(3));
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), 0);
#else
    _exit(0);
#endif
}
}   // namespace

void HubGone_Watch()
{
    static std::once_flag once;
    std::call_once(once, [] {
        Platform_ParentListen();
        std::thread(Watch).detach();
    });
}

void HubGone_SetFolder(const fs::path& folder)
{
    std::lock_guard g(s_lock);
    s_folder = folder;
}

bool HubGone_WaitForLast(const fs::path& folder, uint32_t limitMs)
{
    const auto from = Clock::now();
    bool told = false;
    while (Held(folder))
    {
        if (Clock::now() - from >= milliseconds(limitMs)) return false;
        if (!told) LOG_INFO("hub: this game still runs without its hub, which has gone; waiting until it has saved and ended");
        told = true;
        std::this_thread::sleep_for(milliseconds(50));
    }
    if (told) LOG_INFO("hub: it has ended ({} ms)", std::chrono::duration_cast<milliseconds>(Clock::now() - from).count());
    return true;
}

void HubGone_FinishSaves()
{
    const bool alone = Platform_ParentGone();
    for (const auto until = Clock::now() + std::chrono::seconds(30); alone && Clock::now() < until; std::this_thread::sleep_for(milliseconds(20)))
        if (bool (*busy)() = s_busy; !busy || !busy()) break;
    // (two threads may be here at once. What they share is under s_lock)
    static bool s_closed = false;
    static Clock::time_point s_closeFrom{}, s_openFrom{};
    static std::chrono::seconds s_patience{ 3 };
    for (;; std::this_thread::sleep_for(milliseconds(5)))
    {
        std::lock_guard g(s_lock);
        if (s_closed) return;
        const auto now = Clock::now();
        if (now < s_closeFrom) continue;
        s_closed = true;
        for (SaveGate* gate : s_gates) s_closed = SaveGate_Close(*gate, gate == &g_saveGate && t_saveDepth) && s_closed;
        if (s_closed) return;
        // A save that takes this long may be waiting for a thread that is held up at the gate: that one gets a moment to go on.
        // (each time after twice as long: else saves that are slower than this could let each other in for ever)
        if (s_openFrom == Clock::time_point{}) s_openFrom = now + s_patience;
        if (now < s_openFrom) continue;
        for (SaveGate* gate : s_gates) SaveGate_Open(*gate);
        s_closeFrom = now + milliseconds(100);
        s_openFrom = s_closeFrom + (s_patience *= 2);
    }
}

void HubGone_AlsoSaves(SaveGate* gate)
{
    std::lock_guard g(s_lock);
    if (gate) s_gates.push_back(gate);
}

void HubGone_AlsoBusy(bool (*busy)()) { s_busy = busy; }
