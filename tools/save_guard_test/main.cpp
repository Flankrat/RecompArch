// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_save_guard_test: no save of an Xbox or Xbox 360 game is left half written (runtime/save_guard.cpp).
// The "game" is this program again, in a process of its own that saves all the time, straight into its files as those
// games do: a file made anew, one changed in place, one kept open, and a small one that is removed and made again. It
// is stopped and killed at random moments. Afterwards every file is whole and all are of one save. All in a new
// temporary folder of its own.
// Usage: recomparch_save_guard_test [rounds, default 24]     (exit code 0 when every check passes)
#include "save_backup.h"
#include "platform/save_file.h"
#include "save_guard.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

// ---- what save_guard.cpp and save_backup.cpp need of the program
static std::string s_log;
static bool s_tas = false;
const std::string& IOS_NandRoot()
{
    static const std::string none;
    return none;
}
bool Tas_Active() { return s_tas; }
void Log_Write(int level, const std::string& text) { s_log += std::format("{} {}\n", level, text); }

static int s_failed = 0, s_checks = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        s_checks++;                                                                   \
        if (!(cond)) { s_failed++; printf("FAILED line %d: %s\n", __LINE__, #cond); } \
        fflush(stdout);                                                               \
    } while (0)

static void SleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
static std::string ReadText(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), {} };
}
static void WriteText(const fs::path& p, const std::string& s)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}

// ---- a save: every block says its number, so that a mixture of two shows
constexpr int kBlocks = 24, kBlock = 4096;
static std::string Block(int n, int i)
{
    std::string s = std::format("save {:08} block {:03} ", n, i);
    s.resize(kBlock, (char)('a' + n % 26));
    return s;
}
static std::string Whole(int n)
{
    std::string s;
    for (int i = 0; i < kBlocks; i++) s += Block(n, i);
    return s;
}
static std::string Header(int n) { return std::format("header of save {:08}\n", n); }

static const char* const kAnew = "UDATA/4d410001/one/data.bin";
static const char* const kHeader = "UDATA/4d410001/one/SaveMeta.xbx";
static const char* const kInPlace = "UDATA/4d410001/two/slots.bin";
static const char* const kOpen = "UDATA/4d410001/two/kept.bin";

// Which save the files hold: 0 none at all, -1 not whole or not all of one save
static int Number(const fs::path& game)
{
    const fs::path s = game / "saves";
    int there = 0, n = 0;
    std::error_code ec;
    for (const char* f : { kAnew, kHeader, kInPlace, kOpen }) there += fs::exists(s / f, ec);
    if (!there) return 0;
    const std::string header = ReadText(s / kHeader);
    if (there != 4 || std::sscanf(header.c_str(), "header of save %d", &n) != 1 || n < 1 || header != Header(n)) return -1;
    for (const char* f : { kAnew, kInPlace, kOpen })
        if (ReadText(s / f) != Whole(n)) return -1;
    return n;
}
static int Done(const fs::path& game) { return std::atoi(ReadText(game / "done").c_str()); }

// ---- the game
static std::atomic<bool> s_still{ false };   // paused
static void Turn(int ms)
{
    do SleepMs(ms);
    while (s_still);
}

// Saves for ever: about 0.3 s for a save, then `rest` ms without one. The file "done" (not one of the saves) says the
// number of the last whole one
static std::atomic<bool> s_hangs{ false };   // one whole save, then it stands still in the next, its file open
static std::string CopyHeader(const fs::path& game);
static void SaveAllTheTime(const fs::path& game, int rest)
{
    const fs::path s = game / "saves";
    std::error_code ec;
    int n = std::max(0, Number(game));
    fs::create_directories((s / kAnew).parent_path());
    fs::create_directories((s / kInPlace).parent_path());
    for (const char* f : { kInPlace, kOpen })
        if (!fs::exists(s / f)) WriteText(s / f, "");
    std::fstream kept(s / kOpen, std::ios::binary | std::ios::in | std::ios::out);
    for (;;)
    {
        n++;
        {
            std::ofstream f(s / kAnew, std::ios::binary | std::ios::trunc);
            for (int i = 0; i < kBlocks; i++)
            {
                f << Block(n, i) << std::flush;
                if (i % 6 == 5) Turn(25);
                if (s_hangs && n > 1 && i == 9)
                {
                    WriteText(game / "hangs", "1");
                    for (;;) SleepMs(1000);
                }
            }
        }
        {
            std::fstream f(s / kInPlace, std::ios::binary | std::ios::in | std::ios::out);
            for (int i = kBlocks - 1; i >= 0; i--)
            {
                f.seekp(i * kBlock);
                f << Block(n, i) << std::flush;
                if (i % 6 == 0) Turn(25);
            }
        }
        kept.seekp(0);
        for (int i = 0; i < kBlocks; i++)
        {
            kept << Block(n, i) << std::flush;
            if (i % 6 == 5) Turn(25);
        }
        fs::remove(s / kHeader, ec);
        Turn(25);
        WriteText(s / kHeader, Header(n));
        WriteText(game / "done", std::to_string(n));
        // (the save before must be in the copy, however full the PC is)
        for (int i = 0; s_hangs && i < 12000 && CopyHeader(game) != Header(n); i++) SleepMs(5);
        Turn(rest);
    }
}

[[noreturn]] static void EndNow(int code)   // (as Platform_Terminate: nothing is cleaned up)
{
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), (UINT)code);
#endif
    _exit(code);
}

static SaveGuardGame Game(const fs::path& game)
{
    SaveGuardGame g;
    g.family = "xbox";
    g.saves = game / "saves";
    g.paused = [] { return s_still.load(); };
    g.resume = [] { s_still = false; };
    g.hub = true;
    return g;
}

// The game's program: "saves", "always" (it never rests), "hangs" (in its second save), "crashes" (there too) or "quits" (one save, then it ends by itself). It stops when the
// file "stop" appears, and is paused when "pause" does
static int Child(const fs::path& game, const std::string& mode)
{
    if (mode == "holds")   // (another program that lets nobody else at a save)
    {
#ifdef _WIN32
        CreateFileW((game / "saves" / kHeader).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
#else
        std::fopen((game / "saves" / kHeader).c_str(), "r+b");
#endif
        WriteText(game / "up", "1");
        for (;;) SleepMs(1000);
    }
    SaveGuard_Start(game, Game(game));
    WriteText(game / "log", s_log);
    s_hangs = mode == "hangs" || mode == "crashes";
    WriteText(game / "up", "1");
    std::thread([&] { SaveAllTheTime(game, mode == "always" ? 0 : mode == "quits" ? 60000 : 1500); }).detach();
    std::error_code ec;
    for (;;)
    {
        SleepMs(5);
        if (mode == "quits" && Done(game) == 1) EndNow(0);
        if (mode == "crashes" && fs::exists(game / "hangs", ec)) EndNow(3);
        if (fs::exists(game / "stop", ec))
        {
            const auto t = Clock::now();
            const bool whole = SaveGuard_Stop();
            const int ms = (int)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count();
            WriteText(game / "stopped", std::format("{} {}", whole ? 1 : 0, ms));
            SleepMs(30);   // (the family's own stop; the game still runs)
            EndNow(0);
        }
        if (fs::exists(game / "pause", ec) && !s_still) s_still = true;
    }
}

// ---- this side
static fs::path s_self;
#ifdef _WIN32
using Process = HANDLE;
#else
using Process = pid_t;
#endif
static Process Begin(const fs::path& game, const char* mode)
{
    std::error_code ec;
    fs::create_directories(game);
    for (const char* f : { "up", "stop", "stopped", "pause", "done", "log", "hangs" }) fs::remove(game / f, ec);
    Process p{};
#ifdef _WIN32
    std::wstring line = L"\"" + s_self.wstring() + L"\" --game \"" + game.wstring() + L"\" " + fs::path(mode).wstring();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) CloseHandle(pi.hThread);
    p = pi.hProcess;
#else
    p = fork();
    if (p == 0)
    {
        execl(s_self.c_str(), s_self.c_str(), "--game", game.c_str(), mode, (char*)nullptr);
        _exit(99);
    }
#endif
    for (int i = 0; i < 12000 && !fs::exists(game / "up", ec); i++) SleepMs(5);
    CHECK(fs::exists(game / "up"));
    return p;
}
static int End(Process p, bool kill)   // waits for its end; its exit code
{
#ifdef _WIN32
    if (kill) TerminateProcess(p, 9);
    WaitForSingleObject(p, 60000);
    DWORD code = 77;
    GetExitCodeProcess(p, &code);
    CloseHandle(p);
    return (int)code;
#else
    if (kill) ::kill(p, SIGKILL);
    int st = 0;
    waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
#endif
}
static void UntilInSave(const fs::path& game)
{
    for (int i = 0; i < 20000 && Number(game) >= 0; i++) SleepMs(2);
}
static std::string CopyHeader(const fs::path& game)   // what the whole copy has
{
    const fs::path guard = game / "save_backups/guard";
    return ReadText(guard / ReadText(guard / "current").substr(0, 1) / kHeader);
}
static bool Stopped(const fs::path& game, int& ms)   // what SaveGuard_Stop said, and how long it took
{
    int whole = -1;
    std::sscanf(ReadText(game / "stopped").c_str(), "%d %d", &whole, &ms);
    CHECK(whole >= 0);
    return whole == 1;
}

int main(int argc, char** argv)
{
    if (argc == 4 && !std::strcmp(argv[1], "--game")) return Child(argv[2], argv[3]);
    const int rounds = argc > 1 ? std::atoi(argv[1]) : 24;
    if (rounds < 1)
    {
        printf("usage: recomparch_save_guard_test [rounds, default 24]\n");
        return 0;
    }
    std::error_code ec;
#ifdef _WIN32
    wchar_t me[4096] = {};
    GetModuleFileNameW(nullptr, me, 4095);
    s_self = me;
#else
    s_self = fs::read_symlink("/proc/self/exe", ec);
#endif
    std::random_device seed;
    const fs::path root = fs::temp_directory_path() / std::format("recomparch save guard {}", seed());
    if (!fs::create_directory(root)) { printf("FAILED: no new folder in the temporary one\n"); return 1; }
    std::mt19937 dice(seed());

    // 1. Stop at any moment: the save in work is ended and stays
    {
        const fs::path game = root / "stopped";
        int longest = 0, inSave = 0, thrownAway = 0;
        for (int i = 0; i < rounds; i++)
        {
            const Process p = Begin(game, "saves");
            SleepMs(200 + (int)(dice() % 2500));
            const int before = Done(game);
            const bool torn = Number(game) < 0;
            WriteText(game / "stop", "");
            CHECK(End(p, false) == 0);
            int ms = 0;
            const bool whole = Stopped(game, ms);
            SaveGuard_Settle(game, 0);
            const int n = Number(game);
            CHECK(n >= 0);
            // (a full PC can need more than the 2 s for the save: then the one before it is right)
            CHECK(!whole || n >= before);
            CHECK(!fs::exists(game / "save_backups/guard/session"));
            inSave += torn, longest = std::max(longest, ms), thrownAway += !whole;
        }
        printf("%d stops, %d in the middle of a save; Stop took %d ms at most, %d saves were not through by then\n", rounds, inSave, longest, thrownAway);
    }
    // 2. Killed at any moment
    {
        const fs::path game = root / "killed";
        int cut = 0, last = 0;
        for (int i = 0; i < rounds; i++)
        {
            const Process p = Begin(game, "saves");
            CHECK(ReadText(game / "log").empty());
            // (the first one plays until a save is in the copy, so that there is one to come back)
            for (int k = 0; !i && k < 12000 && CopyHeader(game).empty(); k++) SleepMs(5);
            SleepMs(200 + (int)(dice() % 4000));
            End(p, true);
            const bool torn = Number(game) < 0;
            const bool back = SaveGuard_Settle(game, 9);
            const int n = Number(game);
            CHECK(n >= last);   // (whole, and never further back than where this session began)
            CHECK(!torn || (back && fs::exists(game / "save_backups/guard/cut_off")));
            CHECK(!SaveGuard_Settle(game, 9));   // (once)
            cut += torn, last = std::max(last, n);
        }
        CHECK(last > 0);
        printf("%d kills, %d in the middle of a save; %d saves made\n", rounds, cut, last);
        // the hub is gone as well: the next start puts the save back, before the game sees it
        const Process p = Begin(game, "saves");
        UntilInSave(game);
        End(p, true);
        if (Number(game) < 0)
        {
            const Process q = Begin(game, "saves");
            CHECK(ReadText(game / "log").find("in the middle of a save") != std::string::npos);
            End(q, true);
            SaveGuard_Settle(game, 9);
            CHECK(Number(game) >= last);
        }
    }
    // 3. Paused in the middle of a save, for longer than a save has to rest: no copy is made of that. Stopped then, the
    // game runs on until the save is whole; killed, the one before it comes back (here: none)
    for (const auto& [kill, pause] : { std::pair{ false, 1800 }, { true, 1800 }, { true, 11500 } })   // (the last: longer than any other limit)
    {
        const fs::path game = root / (kill ? "paused and killed" : "paused");
        bool torn = false;
        bool whole = false;
        // (stopped: the save it was in must be ended once in a few tries; a full PC may not manage each)
        for (int i = 0, tries = 0; i < 20 && (!torn || (!kill && !whole && tries < 5)); i++)
        {
            fs::remove_all(game, ec);
            const Process p = Begin(game, "saves");
            UntilInSave(game);
            WriteText(game / "pause", "");
            SleepMs(pause);
            torn = Number(game) < 0;
            fs::remove(game / "pause", ec);
            if (!kill) WriteText(game / "stop", "");
            End(p, kill);
            SaveGuard_Settle(game, kill ? 9 : 0);
            if (!torn) continue;
            tries++;
            int ms = 0;
            whole = !kill && Stopped(game, ms);
            CHECK(Number(game) == (whole ? 1 : 0));
        }
        CHECK(torn && (kill || whole));
    }
    // 4. A game that never rests: Stop ends all the same, and the save it was at is thrown away
    {
        const fs::path game = root / "always";
        const Process p = Begin(game, "always");
        SleepMs(1500);
        WriteText(game / "stop", "");
        CHECK(End(p, false) == 0);
        int ms = 0;
        CHECK(!Stopped(game, ms));
        printf("a game that never rests: Stop took %d ms\n", ms);
        CHECK(ms >= 1600);
        SaveGuard_Settle(game, 0);
        CHECK(Number(game) == 0);
    }
    // 5. The game ends by itself right after a save: that save stays
    {
        const fs::path game = root / "quits";
        const int code = End(Begin(game, "quits"), false);
        CHECK(code == 0);
        CHECK(!SaveGuard_Settle(game, code));
        CHECK(Number(game) == 1);
    }
    // 5b. It crashes in the middle of a save, or hangs there for longer than a save has to rest, and is stopped or killed
    // then: the save before comes back
    for (const char* how : { "crashes", "stopped", "killed" })
    {
        const fs::path game = root / std::format("half, {}", how);
        const bool crash = !std::strcmp(how, "crashes"), stop = !std::strcmp(how, "stopped");
        const Process p = Begin(game, crash ? "crashes" : "hangs");
        for (int i = 0; i < 12000 && !fs::exists(game / "hangs", ec); i++) SleepMs(5);
        CHECK(fs::exists(game / "hangs"));
        if (!crash) SleepMs(3000);
        if (stop) WriteText(game / "stop", "");
        const int code = End(p, !crash && !stop);
        CHECK(Number(game) == -1);
        int ms = 0;
        if (stop)
        {
            CHECK(!Stopped(game, ms));
            printf("a game that hangs in a save: Stop took %d ms\n", ms);
            CHECK(ms < 5000);   // (2 s, and time for a full PC)
        }
        CHECK((code == 0) == stop);
        CHECK(SaveGuard_Settle(game, code));
        CHECK(Number(game) == 1);
    }
    // 6. The first copy can't be made (a full disk): no session is opened, the saves are left alone
    const auto header = [](const fs::path& in) { return ReadText(in / kHeader); };
    {
        const fs::path game = root / "full";
        WriteText(game / "saves" / kHeader, Header(1));
        g_saveGuardFailCopy = [] { return true; };
        CHECK(!SaveGuard_Start(game, Game(game)));
        CHECK(s_log.find("no copy of them could be made") != std::string::npos);
        CHECK(!fs::exists(game / "save_backups/guard/session"));
        CHECK(SaveGuard_Stop());
        CHECK(header(game / "saves") == Header(1));
        g_saveGuardFailCopy = nullptr;
    }
    // 7. The disk gets full while the game runs: the copy from before stays the whole one. At rest at Stop, the saves count
    // as they are
    {
        const fs::path game = root / "full later";
        WriteText(game / "saves" / kHeader, Header(1));
        CHECK(!SaveGuard_Start(game, Game(game)));
        g_saveGuardFailCopy = [] { return true; };
        WriteText(game / "saves" / kHeader, Header(2));
        SleepMs(1800);
        CHECK(CopyHeader(game) == Header(1));
        CHECK(SaveGuard_Stop());
        CHECK(!SaveGuard_Settle(game, 0));
        CHECK(header(game / "saves") == Header(2));
        g_saveGuardFailCopy = nullptr;
    }
    // 7a. A save begins right before the last one is copied, and stands still: it isn't taken for that one
    {
        const fs::path game = root / "just begun";
        static fs::path save;
        static std::atomic<bool> begun;
        save = game / "saves" / kHeader, begun = false;
        WriteText(save, Header(1));
        CHECK(!SaveGuard_Start(game, Game(game)));
        g_saveGuardBeforeCopy = [] {
            if (!begun) WriteText(save, "half");
            begun = true;
        };
        WriteText(save, Header(2));
        for (int i = 0; i < 12000 && !begun; i++) SleepMs(5);
        const auto t = Clock::now();
        bool taken = false;
        while (Clock::now() - t < std::chrono::milliseconds(700))   // (at rest for a second it is whole)
        {
            const bool half = CopyHeader(game) == "half";
            taken |= half && Clock::now() - t < std::chrono::milliseconds(900);
            SleepMs(20);
        }
        CHECK(begun && !taken);
        CHECK(SaveGuard_Stop());
        g_saveGuardBeforeCopy = nullptr;
        SaveGuard_Settle(game, 0);
    }
    // 7a2. The saves change while they are copied: that mixture isn't taken. And what a copy consists of is on the disk itself
    {
        const fs::path game = root / "changes in the copy";
        static fs::path first, save;
        static std::atomic<bool> changed;
        first = game / "saves/UDATA/4d410001/one/A.bin", save = game / "saves" / kHeader, changed = false;
        WriteText(first, "A 1");
        WriteText(save, Header(1));
        const int flushed = g_saveFileFlushes;
        CHECK(!SaveGuard_Start(game, Game(game)));
        CHECK(g_saveFileFlushes - flushed >= 5);   // (both files, and the guard's own three)
        g_saveGuardFailCopy = [] {   // (called when the first file has been read)
            if (!changed) WriteText(first, "A 3 "), WriteText(save, Header(3) + " ");
            changed = true;
            return false;
        };
        WriteText(first, "A 2");
        WriteText(save, Header(2));
        bool mixed = false;
        for (int i = 0; i < 6000 && CopyHeader(game) != Header(3) + " "; i++) SleepMs(2);
        const fs::path guard = game / "save_backups/guard";
        mixed = ReadText(guard / ReadText(guard / "current").substr(0, 1) / "UDATA/4d410001/one/A.bin") != "A 3 ";
        CHECK(changed && !mixed);
        g_saveGuardFailCopy = nullptr;
        SaveGuard_Stop();
        SaveGuard_Settle(game, 0);
    }
    // 7a3. Stop, while the game sleeps again and again in the middle of a save, or has removed the save and not yet written
    // the new one: it is waited for
    for (const bool removes : { false, true })
    {
        const fs::path game = root / (removes ? "removed, then written" : "sleeps in a save"), save = game / "saves" / kHeader;
        WriteText(save, Header(1));
        CHECK(!SaveGuard_Start(game, Game(game)));
        const auto t = Clock::now();
        std::thread writer([&] {
            if (removes)
            {
                fs::remove(save);
                SleepMs(700);
                WriteText(save, Header(2));
                return;
            }
            std::fstream f(save, std::ios::binary | std::ios::in | std::ios::out);
            for (const char c : std::string("SAVED")) f.put(c).flush(), SleepMs(200);
        });
        SleepMs(150);
        const bool whole = SaveGuard_Stop();
        writer.join();
        if (Clock::now() - t < std::chrono::milliseconds(2500)) CHECK(whole);   // (else the PC gave it no time)
        const bool back = SaveGuard_Settle(game, 0);
        CHECK(back == !whole);
        CHECK(header(game / "saves") == (!whole ? Header(1) : removes ? Header(2) : "SAVED" + Header(1).substr(5)));
    }
    // 7a4. The game begins a save anew over one that was never copied, and hangs: that isn't a whole one either
    {
        const fs::path game = root / "over one not copied", save = game / "saves" / kHeader;
        fs::create_directories(game / "saves");
        g_saveGuardAnewMs = 8000;
        static std::atomic<int> looks;
        looks = 0;
        SaveGuardGame g = Game(game);
        g.paused = [] { return looks++, false; };   // (asked at each look)
        CHECK(!SaveGuard_Start(game, g));
        WriteText(save, Header(1));
        for (const int seen = looks; looks < seen + 3;) SleepMs(5);
        std::ofstream f(save, std::ios::binary | std::ios::trunc);
        f << "half" << std::flush;
        SleepMs(3000);
        CHECK(CopyHeader(game).empty());
        f.close();
        SaveGuard_Stop();
        SaveGuard_Settle(game, 0);
        g_saveGuardAnewMs = 30000;
    }
    // 7b. The game removes its save to write it anew: gone at Stop, it comes back; gone for longer, that is what the game wants
    for (const bool soon : { true, false })
    {
        const fs::path game = root / (soon ? "removed" : "removed for good"), save = game / "saves" / kHeader;
        WriteText(save, Header(1));
        CHECK(!SaveGuard_Start(game, Game(game)));
        fs::remove(save);
        if (!soon) SleepMs(5000);
        const auto t = Clock::now();
        CHECK(SaveGuard_Stop() == !soon);
        CHECK(Clock::now() - t < std::chrono::seconds(4));
        CHECK(SaveGuard_Settle(game, 0) == soon);
        CHECK(header(game / "saves") == (soon ? Header(1) : ""));
    }
    // 7c. A save begun anew and never closed, longer than the old one in the end: the old one stays in the copy, until the
    // game has gone on like that for long. Shorter than the old one it never counts
    for (const bool longer : { true, false })
    {
        const fs::path game = root / (longer ? "never closed" : "never closed, shorter"), save = game / "saves" / kHeader;
        WriteText(save, Header(1));
        g_saveGuardAnewMs = 8000;
        CHECK(!SaveGuard_Start(game, Game(game)));
        std::ofstream f(save, std::ios::binary | std::ios::trunc);
        SleepMs(600);
        f << (longer ? Header(2) + Header(2) : "half") << std::flush;
        SleepMs(3000);
        CHECK(CopyHeader(game) == Header(1));
        for (int i = 0; i < (longer ? 6000 : 2000) && CopyHeader(game) == Header(1); i++) SleepMs(5);
        CHECK(CopyHeader(game) == (longer ? Header(2) + Header(2) : Header(1)));
        CHECK(SaveGuard_Stop() == longer);
        f.close();
        CHECK(SaveGuard_Settle(game, 0) == !longer);
        CHECK(header(game / "saves") == CopyHeader(game));
        g_saveGuardAnewMs = 30000;
    }
    // 7d. Another program holds the save at Stop, which is shorter than before: it is the save all the same, and Stop is quick
    {
        const fs::path game = root / "held", save = game / "saves" / kHeader;
        WriteText(save, Header(1) + Header(1));
        CHECK(!SaveGuard_Start(game, Game(game)));
        WriteText(save, Header(2));
        const Process p = Begin(game, "holds");
        SleepMs(6000);   // (Windows takes its time to say who holds it; until then it counts as the game's own)
        const auto t = Clock::now();
        CHECK(SaveGuard_Stop());
        CHECK(Clock::now() - t < std::chrono::seconds(4));
        const bool back = SaveGuard_Settle(game, 0);
        End(p, true);
        CHECK(!back && !SaveGuard_Settle(game, 0));
        CHECK(header(game / "saves") == Header(2));
    }
    // 7e. The disk is full, or another program holds the save, when the save before is to come back: what is there stays
    // whole under its name, and the next try does it. What was there is kept
    for (const bool full : { true, false })
    {
        const fs::path game = root / (full ? "full, then back" : "held, then back"), save = game / "saves" / kHeader;
        const char* const first = "UDATA/4d410001/one/A.bin";   // (its turn comes before the one that fails)
        WriteText(save, Header(1));
        WriteText(game / "saves" / first, "old");
        CHECK(!SaveGuard_Start(game, Game(game)));
        CHECK(SaveGuard_Stop());   // (with a hub the session is still open)
        WriteText(save, Header(2));
        WriteText(game / "saves" / first, "newer");
        WriteText(game / "saves" / kAnew, "new");
        if (full) g_saveFileFailClose = [](const fs::path& p) { return p.filename().string().rfind("SaveMeta", 0) == 0; };
        else g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.filename() == "SaveMeta.xbx"; };
        CHECK(!SaveGuard_Settle(game, 0));
        g_saveFileFailClose = nullptr, g_saveFileFailRename = nullptr;
        const fs::path cutOff = game / "save_backups/guard/cut_off";
        CHECK(header(game / "saves") == Header(2) || (!full && header(cutOff) == Header(2)));
        CHECK(ReadText(game / "saves" / kAnew) == "new");
        CHECK(!SaveGuard_Settle(game, 0));   // (only the next start tries again)
        CHECK(SaveGuard_Start(game, Game(game)) == SaveGuard_PutBack);
        CHECK(SaveGuard_Stop());
        SaveGuard_Settle(game, 0);
        CHECK(header(game / "saves") == Header(1) && header(cutOff) == Header(2));
        CHECK(!fs::exists(game / "saves" / kAnew) && ReadText(cutOff / kAnew) == "new");
        CHECK(ReadText(game / "saves" / first) == "old" && ReadText(cutOff / first) == "newer");
    }
    // 7f. The save before can't be put back at the next start either: the saves stay, the copy goes beside them, and what is
    // played from there on is never thrown away for it
    for (const bool stop : { true, false })
    {
        const fs::path game = root / (stop ? "given up, stopped" : "given up, ended"), save = game / "saves" / kHeader;
        const auto fails = [](const fs::path&, const fs::path& to) { return to.filename() == "SaveMeta.xbx"; };
        WriteText(save, Header(1));
        CHECK(!SaveGuard_Start(game, Game(game)));
        CHECK(SaveGuard_Stop());
        WriteText(save, "half");
        g_saveFileFailRename = fails;
        CHECK(!SaveGuard_Settle(game, 9));
        CHECK(SaveGuard_Start(game, Game(game)) == SaveGuard_CopyBeside);
        g_saveFileFailRename = nullptr;
        CHECK(ReadText(game / "save_backups/last_whole_save" / kHeader) == Header(1));
        CHECK(header(game / "saves") == "half");
        WriteText(save, Header(5));
        for (int i = 0; i < 6000 && CopyHeader(game) != Header(5); i++) SleepMs(5);
        CHECK(CopyHeader(game) == Header(5));
        if (stop) CHECK(SaveGuard_Stop());
        CHECK(!SaveGuard_Settle(game, 0));
        CHECK(header(game / "saves") == Header(5));
        if (!stop) SaveGuard_Stop();
    }
    // 7g. No copy can be made for a while, then a crash: saves that were whole stay, though the copy is older. The same when
    // there isn't even room for the note of them
    for (const bool note : { true, false })
    {
        const fs::path game = root / (note ? "no copy" : "no copy, no note"), save = game / "saves" / kHeader;
        WriteText(save, Header(1));
        CHECK(!SaveGuard_Start(game, Game(game)));
        g_saveGuardFailCopy = [] { return true; };
        if (!note) g_saveFileFailClose = [](const fs::path& p) { return p.filename().string().rfind("rest", 0) == 0; };
        WriteText(save, Header(2));
        SleepMs(3000);
        WriteText(save, Header(3));
        SleepMs(2500);   // (before the next try of a copy, 5 s after the last)
        CHECK(CopyHeader(game) == Header(1));
        CHECK(!SaveGuard_Settle(game, 9));
        CHECK(header(game / "saves") == Header(3));
        g_saveGuardFailCopy = nullptr, g_saveFileFailClose = nullptr;
        // (copies can be made again: a save cut off after that goes back to the last one)
        WriteText(save, Header(4));
        for (int i = 0; i < 6000 && CopyHeader(game) != Header(4); i++) SleepMs(5);
        SleepMs(500);
        if (!note)
        {
            WriteText(save, "half");
            CHECK(SaveGuard_Settle(game, 9));
            CHECK(header(game / "saves") == Header(4));
        }
        SaveGuard_Stop();
        SaveGuard_Settle(game, 0);
    }
    // 7h. Reset in place: it waits for the save. One that is never through isn't reset
    {
        const fs::path game = root / "reset", save = game / "saves" / kHeader;
        WriteText(save, Header(1) + Header(1));
        CHECK(!SaveGuard_Start(game, Game(game)));
        CHECK(SaveGuard_BeforeReset());
        std::thread([&] {
            std::ofstream f(save, std::ios::binary | std::ios::trunc);
            for (int i = 0; i < 4; i++) f << "part" << std::flush, SleepMs(100);
        }).detach();
        SleepMs(150);
        CHECK(SaveGuard_BeforeReset());
        CHECK(header(game / "saves") == "partpartpartpart");
        {
            std::ofstream f(save, std::ios::binary | std::ios::trunc);
            f << "half" << std::flush;
            const auto t = Clock::now();
            CHECK(!SaveGuard_BeforeReset());
            CHECK(Clock::now() - t < std::chrono::seconds(4));
            CHECK(!SaveGuard_Stop());
        }
        CHECK(SaveGuard_Settle(game, 0));
        CHECK(header(game / "saves") == "partpartpartpart");
        // two sessions cut off one after the other: both are kept
        CHECK(!SaveGuard_Start(game, Game(game)));
        WriteText(save, "half again");
        CHECK(SaveGuard_Settle(game, 9));
        CHECK(header(game / "save_backups/guard/cut_off") == "half again" && header(game / "save_backups/guard/cut_off_before") == "half");
        SaveGuard_Stop();
        SaveGuard_Settle(game, 0);
    }
    // 7i. The 30 s count from the file's last write, whatever else changes
    {
        const fs::path game = root / "in pieces", save = game / "saves" / kHeader;
        WriteText(save, Header(1));
        g_saveGuardAnewMs = 4000;
        CHECK(!SaveGuard_Start(game, Game(game)));
        std::ofstream f(save, std::ios::binary | std::ios::trunc);
        SleepMs(600);
        bool taken = false;
        for (int i = 0; i < 6; i++)
        {
            f << Header(2) << std::flush;
            const auto t = Clock::now();
            while (Clock::now() - t < std::chrono::milliseconds(1700)) taken |= CopyHeader(game) != Header(1), SleepMs(50);
        }
        CHECK(!taken);
        for (int i = 0; i < 60 && CopyHeader(game) == Header(1); i++) WriteText(game / "saves" / kAnew, std::format("{}", i)), SleepMs(500);
        CHECK(CopyHeader(game).size() == 6 * Header(2).size());
        f.close();
        SaveGuard_Stop();
        SaveGuard_Settle(game, 0);
        g_saveGuardAnewMs = 30000;
    }
    // 7j. The game's folder is moved before the next start
    {
        const fs::path before = root / "before", now = root / "now";
        const Process p = Begin(before, "hangs");
        for (int i = 0; i < 12000 && !fs::exists(before / "hangs", ec); i++) SleepMs(5);
        End(p, true);
        CHECK(Number(before) == -1);
        fs::rename(before, now);
        CHECK(SaveGuard_Start(now, Game(now)) == SaveGuard_PutBack);
        CHECK(Number(now) == 1 && !fs::exists(before));
        SaveGuard_Stop();
        SaveGuard_Settle(now, 0);
    }
#ifdef _WIN32
    // 7k. Only the case of the name changes, which is the same file there
    {
        const fs::path game = root / "case", save = game / "saves" / kAnew;
        WriteText(save, "old");
        CHECK(!SaveGuard_Start(game, Game(game)));
        fs::remove(save);
        WriteText(save.parent_path() / "DATA.BIN", "ha");
        CHECK(SaveGuard_Settle(game, 9));
        CHECK(ReadText(save) == "old" && ReadText(game / "save_backups/guard/cut_off" / kAnew) == "ha");
        SaveGuard_Stop();
        SaveGuard_Settle(game, 0);
    }
#endif
    // 8. A TAS run has saves of its own: nothing is done
    {
        const fs::path game = root / "tas";
        WriteText(game / "saves" / kHeader, Header(1));
        s_tas = true;
        CHECK(!SaveGuard_Start(game, Game(game)));
        CHECK(!fs::exists(game / "save_backups"));
        s_tas = false;
    }
    fs::remove_all(root, ec);
    CHECK(!fs::exists(root));
    printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
