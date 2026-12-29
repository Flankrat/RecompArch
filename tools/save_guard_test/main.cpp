// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_save_guard_test: Stop waits for the save of an Xbox or Xbox 360 game, its last whole save is copied, and
// the game's own saves are never touched (runtime/save_guard.cpp).
// The "game" is this program again, in a process of its own that saves again and again, straight into its files as those
// games do: a file made anew, one changed in place, one kept open, and a small one that is removed and made again. It
// is stopped and killed at random moments. All in a new temporary folder of its own.
// Usage: recomparch_save_guard_test [rounds, default 24]     (exit code 0 when every check passes)
#include "platform/save_file.h"
#include "save_backup.h"
#include "save_guard.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include "platform/self_path.h"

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
static int Since(Clock::time_point t) { return (int)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count(); }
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
// Everything in a folder: names, contents and times
static std::map<std::string, std::pair<std::string, fs::file_time_type>> All(const fs::path& folder)
{
    std::map<std::string, std::pair<std::string, fs::file_time_type>> all;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, ec), none; !ec && it != none; it.increment(ec))
        all[it->path().lexically_relative(folder).generic_string()] = { it->is_directory() ? "" : ReadText(it->path()), it->is_directory() ? fs::file_time_type() : it->last_write_time() };
    return all;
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

// Which save lies in this folder: 0 none at all, -1 not whole or not all of one save
static int Number(const fs::path& s)
{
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
static fs::path Copies(const fs::path& game) { return game / "save_backups/last_whole_save"; }
static int Done(const fs::path& game) { return std::atoi(ReadText(game / "done").c_str()); }

// ---- the game
static std::atomic<bool> s_still{ false };   // paused
static std::atomic<Clock::time_point> s_begun{};   // when its last save began
static std::atomic<int> s_longest{ 0 };      // ms of its longest save
constexpr int kSteps = 13;                   // rests in one save, the last one while its header is gone
static std::atomic<int> s_pauseAt{ 0 }, s_hangAt{ 0 };   // it is paused, or gets no further, at this rest of a save (0: never)
static int s_step = 0;
static Clock::time_point s_next;
// A rest. By the clock: where sleeps are longer than asked for (a full PC; GitHub's Macs), the next rests are shorter, so that a
// save stays about as long as it is meant to be
static void Turn(int ms)
{
    s_next += std::chrono::milliseconds(ms);
    std::this_thread::sleep_until(s_next);
    s_step++;
    while (s_step == s_hangAt) SleepMs(50);
    if (s_step == s_pauseAt.load()) s_pauseAt = 0, s_still = true;
    if (!s_still) return;
    while (s_still) SleepMs(2);
    s_next = Clock::now();
}

// Saves for ever: about 0.35 s for a save, then `rest` ms without one. The file "done" (not one of the saves) says the
// number of the last whole one
static void SaveAllTheTime(const fs::path& game, int rest)
{
    const fs::path s = game / "saves";
    std::error_code ec;
    int n = std::max(Done(game), std::max(0, Number(s)));
    fs::create_directories((s / kAnew).parent_path());
    fs::create_directories((s / kInPlace).parent_path());
    for (const char* f : { kInPlace, kOpen })
        if (!fs::exists(s / f)) WriteText(s / f, "");
    std::fstream kept(s / kOpen, std::ios::binary | std::ios::in | std::ios::out);
    for (;;)
    {
        n++;
        s_step = 0;
        s_begun = s_next = Clock::now();
        {
            std::ofstream f(s / kAnew, std::ios::binary | std::ios::trunc);
            for (int i = 0; i < kBlocks; i++)
            {
                f << Block(n, i) << std::flush;
                if (i % 6 == 5) Turn(25);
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
        s_longest = std::max(s_longest.load(), Since(s_begun));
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
    return g;
}

// The game's program: "saves", "always" (it never rests), "half" (one whole save, half a one, then a crash) or "quits" (one
// save, then it ends by itself). It stops when the file "stop" appears. The file "pause" says at which rest of a save it is
// paused; it answers with the file "still"
static int Child(const fs::path& game, const std::string& mode)
{
    WriteText(game / "told", SaveGuard_Start(game, Game(game)).string());
    WriteText(game / "up", "1");
    const int first = Done(game);
    int asked = 0;
    std::error_code ec;
    if (mode == "start only") EndNow(9);
    std::thread([&] { SaveAllTheTime(game, mode == "always" ? 0 : mode == "quits" ? 60000 : 3000); }).detach();
    for (;;)
    {
        SleepMs(5);
        // (its next save gets no further than its middle, however late this thread looks)
        if (mode == "half" && !s_hangAt && Number(Copies(game) / "newest") > 0) s_hangAt = kSteps / 2;
        if (s_hangAt && Number(game / "saves") < 0)
        {
            SleepMs(200);   // (two looks)
            EndNow(3);
        }
        if (mode == "quits" && Done(game) > first)
        {
            SleepMs(150);   // (a look has seen the save)
            SaveGuard_Ended();
            EndNow(0);
        }
        if (fs::exists(game / "stop", ec))
        {
            const auto t = Clock::now();
            const bool whole = SaveGuard_Wait();
            const auto answer = Clock::now();
            const int ms = Since(t);
            SleepMs(30);   // (the family's own stop; the game still runs)
            s_still = true;
            // (a save that began with the answer or after it: nobody can wait for that one)
            const bool late = s_begun.load() > answer - std::chrono::milliseconds(150);
            WriteText(game / "stopped", std::format("{} {} {}", whole && !late ? 1 : 0, ms, s_longest.load()));
            EndNow(0);
        }
        if (!asked && (asked = std::atoi(ReadText(game / "pause").c_str())) > 0) s_pauseAt = asked;
        if (s_still && !fs::exists(game / "still", ec)) WriteText(game / "still", "1");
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
    for (const char* f : { "up", "stop", "stopped", "pause", "still", "told" }) fs::remove(game / f, ec);
    Process p{};
#ifdef _WIN32
    std::wstring line = L"\"" + s_self.wstring() + L"\" --game \"" + game.wstring() + L"\" \"" + fs::path(mode).wstring() + L"\"";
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
// The next start of that game: what it says, and that it leaves the saves as they are
static fs::path NextStart(const fs::path& game)
{
    const auto before = All(game / "saves");
    End(Begin(game, "start only"), false);
    CHECK(All(game / "saves") == before);
    return ReadText(game / "told");
}
static int s_longestSave = 0;   // ms, of all games that were stopped
static bool Stopped(const fs::path& game, int& ms)   // what SaveGuard_Wait said, and how long it took
{
    int whole = -1, longest = 0;
    std::sscanf(ReadText(game / "stopped").c_str(), "%d %d %d", &whole, &ms, &longest);
    s_longestSave = std::max(s_longestSave, longest);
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
    s_self = Platform_SelfPath();
#endif
    std::random_device seed;
    const fs::path root = fs::temp_directory_path() / std::format("recomparch save guard {}", seed());
    if (!fs::create_directory(root)) { printf("FAILED: no new folder in the temporary one\n"); return 1; }
    std::mt19937 dice(seed());
    {
        int most = 0;
        const auto t = Clock::now();
        for (int i = 0; i < 40; i++)
        {
            const auto one = Clock::now();
            SleepMs(25);
            most = std::max(most, Since(one));
        }
        printf("a sleep of 25 ms takes %d ms here, %d at most\n", Since(t) / 40, most);
    }

    // 1. Stop at any moment: the save in work is ended. Nobody is told anything afterwards
    {
        const fs::path game = root / "stopped";
        int longest = 0, inSave = 0, notThrough = 0;
        for (int i = 0; i < rounds; i++)
        {
            const Process p = Begin(game, "saves");
            SleepMs(200 + (int)(dice() % 4000));
            const int before = Done(game);
            const bool torn = Number(game / "saves") < 0;
            WriteText(game / "stop", "");
            CHECK(End(p, false) == 0);
            int ms = 0;
            const bool whole = Stopped(game, ms);
            const int n = Number(game / "saves");
            if (whole) CHECK(n >= before);
            const fs::path told = NextStart(game);
            if (whole) CHECK(told.empty());
            CHECK(ms < 5000);   // (2 s, and time for a full PC)
            inSave += torn, longest = std::max(longest, ms), notThrough += !whole;
        }
        CHECK(notThrough <= rounds / 4);
        printf("%d stops, %d in the middle of a save; Stop took %d ms at most, %d saves were not through by then; the longest save %d ms\n", rounds, inSave, longest, notThrough, s_longestSave);
    }
    // 2. Killed at any moment: the saves stay exactly as the game left them. What is told points at a whole copy
    {
        const fs::path game = root / "killed";
        int cut = 0, said = 0, needless = 0;
        bool missed = false;   // killed before the guard had looked at the save that had just begun: the half one is copied
        for (int i = 0; i < rounds; i++)
        {
            const Process p = Begin(game, "saves");
            for (int k = 0; !i && k < 12000 && Number(Copies(game) / "newest") < 1; k++) SleepMs(5);
            SleepMs(200 + (int)(dice() % 4000));
            End(p, true);
            const bool torn = Number(game / "saves") < 0;
            const fs::path told = NextStart(game);
            if (!told.empty()) CHECK(told == Copies(game) / "before_cut_off" && (missed || Number(told) > 0));
            missed = (torn && told.empty()) || (missed && Number(Copies(game) / "newest") < 1);
            CHECK(NextStart(game).empty());   // (once)
            cut += torn, said += torn && !told.empty(), needless += !torn && !told.empty();
        }
        printf("%d kills, %d in the middle of a save, %d of these told; told without need: %d\n", rounds, cut, said, needless);
    }
    // 3. A crash well inside a save: told, and the copy is the save before
    {
        const fs::path game = root / "crashed";
        CHECK(End(Begin(game, "half"), false) == 3);
        const auto left = All(game / "saves");
        CHECK(Number(game / "saves") == -1);
        const fs::path told = NextStart(game);
        CHECK(!told.empty() && Number(told) >= 1);
        // (the half one isn't copied, also not when the game is started again and again)
        CHECK(NextStart(game).empty() && NextStart(game).empty());
        CHECK(Number(Copies(game) / "newest") == Number(told));
        CHECK(All(game / "saves") == left);
        // the copy stays while the game is played on
        const Process p = Begin(game, "saves");
        const int was = Number(told);
        for (int k = 0; k < 12000 && Number(Copies(game) / "older") <= was; k++) SleepMs(5);
        CHECK(Number(told) == was && Number(Copies(game) / "newest") > was);
        End(p, true);
    }
    // 4. Paused in the middle of a save, for longer than any limit: that isn't rest. Stopped then, the game runs on until the
    // save is through
    {
        const fs::path game = root / "paused";
        bool whole = false;
        for (int i = 0; i < 20 && !whole; i++)
        {
            fs::remove_all(game, ec);
            const Process p = Begin(game, "saves");
            // (in the middle of a save, then each time a rest further into it. Stop has 1.7 s for two looks, what is left of the
            // save and the second of rest after it: on a slow PC, whose sleeps are longer than asked for, that can be too short)
            WriteText(game / "pause", std::to_string(std::min(kSteps / 2 + i, kSteps)));
            for (int k = 0; k < 12000 && !fs::exists(game / "still", ec); k++) SleepMs(5);
            SleepMs(i ? 1500 : 11500);
            CHECK(Number(game / "saves") < 0);
            CHECK(Number(Copies(game) / "newest") >= 0);   // (no copy of the half one)
            fs::remove(game / "pause", ec);
            WriteText(game / "stop", "");
            End(p, false);
            int ms = 0;
            const bool through = Stopped(game, ms);
            if (through) CHECK(Number(game / "saves") >= 1);
            else printf("paused at rest %d of %d: not through after %d ms\n", std::min(kSteps / 2 + i, kSteps), kSteps, ms);
            whole = through;
        }
        CHECK(whole);
    }
    // 5. A game that never rests: Stop ends all the same
    {
        const fs::path game = root / "always";
        const Process p = Begin(game, "always");
        SleepMs(1500);
        WriteText(game / "stop", "");
        CHECK(End(p, false) == 0);
        int ms = 0;
        CHECK(!Stopped(game, ms) && ms >= 1600 && ms < 5000);
        printf("a game that never rests: Stop took %d ms\n", ms);
        NextStart(game);
    }
    // 6. The game ends by itself right after a save: nothing to tell
    {
        const fs::path game = root / "quits";
        for (const int n : { 1, 2 })
        {
            CHECK(End(Begin(game, "quits"), false) == 0);
            CHECK(Number(game / "saves") == n);
            CHECK(NextStart(game).empty());
        }
    }

    // ---- in this process: what games do with their files. `play` runs with the guard; afterwards the saves are exactly as it
    // left them, whether the game is stopped or ends, and at the next start
    const auto in = [&](const char* name, const std::string& first, const std::function<void(const fs::path& game, const fs::path& save)>& play) {
        const fs::path game = root / name, save = game / "saves" / kHeader;
        if (!first.empty()) WriteText(save, first);
        CHECK(SaveGuard_Start(game, Game(game)).empty());
        // (a file's time goes in steps of some ms on Linux before 6.13: a save of the same size, written right after the first
        // look, could have the very time of the one before it, and nobody could see that it changed)
        SleepMs(20);
        play(game, save);
        const auto left = All(game / "saves");
        SaveGuard_Ended();
        CHECK(SaveGuard_Start(game, Game(game)).empty());
        SaveGuard_Ended();
        CHECK(All(game / "saves") == left);
    };
    const auto wait = [](bool through, int atMost = 4000) {
        const auto t = Clock::now();
        CHECK(SaveGuard_Wait() == through);
        CHECK(Since(t) < atMost);
    };
    const auto copied = [](const fs::path& game, const std::string& what) {
        for (int i = 0; i < 6000 && ReadText(Copies(game) / "newest" / kHeader) != what; i++) SleepMs(5);
        return ReadText(Copies(game) / "newest" / kHeader) == what;
    };
    // 7. The game removes its save and writes it anew 1.3 s later, or sleeps again and again in the middle of one: waited for
    for (const bool removes : { true, false })
        in(removes ? "removed, then written" : "sleeps in a save", Header(1), [&](const fs::path& game, const fs::path& save) {
            const auto t = Clock::now();
            std::thread writer([&] {
                if (removes)
                {
                    fs::remove(save);
                    SleepMs(1300);
                    WriteText(save, Header(2));
                    return;
                }
                std::fstream f(save, std::ios::binary | std::ios::in | std::ios::out);
                f << "SAV" << std::flush;
                for (const auto began = Clock::now(); Since(began) < 700;) SleepMs(20);
                f << "ED" << std::flush;
            });
            SleepMs(200);
            SaveGuard_Wait();
            const std::string then = ReadText(save);
            writer.join();
            // (a full PC that gave the writer no time says nothing)
            if (Since(t) < 2200) CHECK(then == (removes ? Header(2) : "SAVED" + Header(1).substr(5)));
            (void)game;
        });
    // 8. A log begun anew at the start and kept open, a line every 1.5 s; statistics written anew every 0.3 s: the saves beside
    // them are copied, Stop doesn't take longer than its 2 s, and nobody is told that a save was cut off
    for (const bool log : { true, false })
        in(log ? "a log" : "statistics", Header(1), [&](const fs::path& game, const fs::path& save) {
            std::atomic<bool> end{ false };
            std::atomic<int> written{ 0 };
            const fs::path other = save.parent_path() / "log.txt";
            std::thread writer([&] {
                std::ofstream f;
                if (log) f.open(other, std::ios::binary | std::ios::trunc);
                for (int n = 0; !end; n++)
                {
                    if (log) f << "a line of the log\n" << std::flush;
                    else WriteText(other, std::to_string(n));
                    written++;
                    // (by the clock: 150 short sleeps are 5 s and more on a slow PC, and five lines in 30 s make a log)
                    for (const auto t = Clock::now(); Since(t) < (log ? 1500 : 300) && !end;) SleepMs(10);
                }
            });
            SleepMs(16000);
            for (int i = 0; i < 6000 && written < 8; i++) SleepMs(5);   // (a full PC)
            WriteText(save, Header(2));
            CHECK(copied(game, Header(2)));
            const auto t = Clock::now();
            SaveGuard_Wait();
            CHECK(Since(t) < 4000);
            bool saving = false;   // (a line of the log and more goes by)
            for (int i = 0; i < 250; i++, SleepMs(10)) saving |= ReadText(Copies(game) / "session") == "saving\n";
            CHECK(!saving);
            end = true;
            writer.join();
        });
    // 9. A save made anew whose file stays open; a save finished and closed, and the program ends a moment later
    in("kept open", Header(1), [&](const fs::path& game, const fs::path& save) {
        std::ofstream f(save, std::ios::binary | std::ios::trunc);
        f << Header(2) << std::flush;
        CHECK(copied(game, Header(2)));
        wait(true);
        WriteText(game / "saves" / kAnew, "new");
        SleepMs(1000);
        CHECK(ReadText(Copies(game) / "session") == "playing\n");
    });
    // 10. A second start while the first one plays: it changes nothing, also not the copies, and says nothing
    in("twice", Header(1), [&](const fs::path& game, const fs::path& save) {
        std::fstream f(save, std::ios::binary | std::ios::in | std::ios::out);
        f << "half" << std::flush;
        SleepMs(150);
        const auto was = ReadText(Copies(game) / "newest" / kHeader);
        CHECK(NextStart(game).empty());
        CHECK(was == Header(1));
        f << " of it, and the rest" << std::flush;
        CHECK(copied(game, ReadText(save)));
    });
    // 11. No copy can be made (a full disk): the last one stays. Then copies are made again
    in("full", Header(1), [&](const fs::path& game, const fs::path& save) {
        g_saveGuardFailCopy = [] { return true; };
        WriteText(save, Header(2));
        SleepMs(2500);
        CHECK(ReadText(Copies(game) / "newest" / kHeader) == Header(1));
        wait(true);
        g_saveGuardFailCopy = nullptr;
        CHECK(copied(game, Header(2)));
        CHECK(ReadText(Copies(game) / "older" / kHeader) == Header(1));
    });
    // 12. The saves change while they are copied: no mixture becomes the newest copy
    in("changes in the copy", Header(1), [&](const fs::path& game, const fs::path& save) {
        static fs::path first, second;
        static std::atomic<bool> changed;
        first = save.parent_path() / "A.bin", second = save, changed = false;
        g_saveGuardFailCopy = [] {   // (called when the first file has been read)
            if (!changed) WriteText(first, "A 3 "), WriteText(second, Header(3) + " ");
            changed = true;
            return false;
        };
        WriteText(first, "A 2");
        WriteText(save, Header(2));
        CHECK(copied(game, Header(3) + " "));
        CHECK(ReadText(Copies(game) / "newest" / "UDATA/4d410001/one/A.bin") == "A 3 ");
        g_saveGuardFailCopy = nullptr;
    });
    // 12b. Stop in a save that isn't through after the 2 s: the game's start may still return in order, but the next start tells
    {
        const fs::path game = root / "too slow", save = game / "saves" / kHeader;
        WriteText(save, Header(1));
        CHECK(SaveGuard_Start(game, Game(game)).empty());
        std::atomic<bool> end{ false };
        std::thread writer([&] {
            std::ofstream f(save, std::ios::binary | std::ios::trunc);
            while (!end) f << "part" << std::flush, SleepMs(20);
        });
        SleepMs(300);
        wait(false);
        SaveGuard_Ended();
        end = true;
        writer.join();
        const auto left = All(game / "saves");
        const fs::path told = SaveGuard_Start(game, Game(game));
        CHECK(told == Copies(game) / "before_cut_off" && ReadText(told / kHeader) == Header(1));
        SaveGuard_Ended();
        CHECK(All(game / "saves") == left);
    }
    // 13. The player puts a copy back by hand after a cut-off, in a folder that was moved meanwhile: it stays
    {
        const fs::path before = root / "by hand", game = root / "moved";
        End(Begin(before, "half"), false);
        fs::rename(before, game);
        fs::copy(Copies(game) / "newest", game / "saves", fs::copy_options::recursive | fs::copy_options::overwrite_existing);
        const int n = Number(game / "saves");
        CHECK(n >= 1);
        CHECK(NextStart(game).string().find("moved") != std::string::npos);
        CHECK(Number(game / "saves") == n);
    }
    // 14. A TAS run has saves of its own: nothing is done
    {
        const fs::path game = root / "tas";
        WriteText(game / "saves" / kHeader, Header(1));
        s_tas = true;
        CHECK(SaveGuard_Start(game, Game(game)).empty() && SaveGuard_Wait());
        CHECK(!fs::exists(game / "save_backups"));
        s_tas = false;
    }
    fs::remove_all(root, ec);
    CHECK(!fs::exists(root));
    printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
