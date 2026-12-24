// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_save_rest_test: a save that is being written when the player stops, resets or closes the game (platform/save_rest.h),
// and the family of the small consoles (runtime/retro) with it, on a made-up console and a made-up hub.
// The console's memory is 8 KB. A save fills it bit by bit with one number, so half a save is a mixture of two.
// - stopped at 24 random moments, also while paused and right after a reset: the file is always one whole save, and the last one
// - ended by force at 24 random moments: always a whole save, never an older one than before
// - a save that takes longer than two seconds: the file from before stays, and the player hears it; after a reset too
// - a memory that never rests: written every five seconds and once more at the end
// - a full disk, and another program that has the save open: the old save stays; what was blocked comes back at the next start
// Usage: recomparch_save_rest_test                    exit code 0 when every check passes
//        recomparch_save_rest_test --play <folder>    (its own helper: plays and saves until it is ended)
#include "platform/save_file.h"
#include "platform/save_rest.h"
#include "retro/retro_family.h"
#include "../test_harness/run_folder.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <random>
#include <utility>

#ifndef _WIN32
#include <csignal>
#include <sys/wait.h>
#endif

namespace fs = std::filesystem;
typedef std::vector<uint8_t> Bytes;

namespace
{
int s_checks = 0, s_failed = 0;
#define CHECK(cond)                                                                             \
    do {                                                                                        \
        s_checks++;                                                                             \
        if (!(cond)) { s_failed++; std::printf("FAILED line %d: %s\n", __LINE__, #cond); }      \
    } while (0)

constexpr size_t kSize = 8192;
void Rest(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// ---- the made-up console: what it does is set here
struct Plan
{
    std::atomic<int> length{ 20 }, pause{ 40 };   // pictures: a save takes this long, then the game leaves the memory alone for so long
    std::atomic<int> slow{ 0 };                   // milliseconds a picture takes to make
    std::atomic<int> gap{ 0 };                    // pictures it pauses in the middle of a save
    std::atomic<bool> shorter{ false };           // from the next reset on: a save in one picture, then a hundred without
    void Set(int l, int p, int s) { length = l, pause = p, slow = s; }
} s_plan;
std::atomic<uint32_t> s_begun{ 0 }, s_done{ 0 };   // the last number a save began with, and the last that is whole
std::atomic<int> s_runs{ 0 }, s_held{ 0 };         // pictures made; those with a button held
Bytes s_memory;                                    // a copy of the console's, after each picture (looked at only while it stands still)

uint32_t Number(const Bytes& b)   // 0: not one whole save
{
    uint32_t n = 0;
    if (b.size() != kSize) return 0;
    std::memcpy(&n, b.data(), 4);
    for (size_t i = 0; i < b.size(); i += 4)
        if (std::memcmp(&b[i], &n, 4)) return 0;
    return n;
}

struct Console : RetroConsole
{
    Bytes memory = Bytes(kSize, 0);
    uint64_t mark = 0;
    int at = 0;   // the picture within one round of save and pause
    int gap_left = -1;
    uint32_t number = 0, pixel = 0;
    int16_t sound[2 * 800] = {};

    bool Open(const RetroGame&, std::string&, std::string&) override { return true; }
    void Run(const RaPad* pads, uint32_t count) override
    {
        const int length = s_plan.length;
        if (at == length / 2 && gap_left < 0) gap_left = s_plan.gap;
        const bool pausing = gap_left > 0;
        if (pausing) gap_left--;
        else gap_left = -1;
        if (s_plan.slow) Rest(s_plan.slow);
        for (uint32_t p = 0; p < count; p++) s_held += pads[p].buttons != 0;
        if (!pausing && at < length)
        {
            if (!at)
            {
                std::memcpy(&number, memory.data(), 4);
                s_begun = ++number;   // (one more than the memory held: a game that goes on from an old state is noticed)
            }
            const size_t words = kSize / 4, from = words * (size_t)at / (size_t)length, to = words * (size_t)(at + 1) / (size_t)length;
            for (size_t i = from; i < to; i++) std::memcpy(&memory[i * 4], &number, 4);
            mark++;
            if (at + 1 == length) s_done = number;
        }
        if (!pausing && ++at >= length + s_plan.pause) at = 0;
        s_memory = memory;
        s_runs++;
    }
    RetroPicture Picture() const override { return { &pixel, 1, 1, 1, 1.0f }; }
    RetroSound Sound() override { return { sound, 800, 48000 }; }
    double PicturesPerSecond() const override { return 60; }
    void Reset() override   // (the memory stays, as a battery keeps it)
    {
        at = 0;
        if (s_plan.shorter.exchange(false)) s_plan.Set(1, 100, 0);
    }
    uint64_t SaveMark() const override { return mark; }
    Bytes SaveRead() override { return memory; }
    void SaveWrite(const Bytes& data) override { memory = data, memory.resize(kSize, 0), mark++; }
};
constexpr RetroFamilyDef kDef = { "madeup", "Made-up console", "core_madeup", nullptr, 0, []() -> std::unique_ptr<RetroConsole> { return std::make_unique<Console>(); } };

// ---- the made-up hub
fs::path s_folder;
std::mutex s_lock;
std::string s_told;
std::atomic<int> s_pictures{ 0 }, s_sound{ 0 };
std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return { u.begin(), u.end() };
}
RaHost MakeHost()
{
    RaHost h{};
    h.struct_size = sizeof(h);
    h.abi = RA_FAMILY_ABI;
    h.path = [](const RaHost*, RaPathKind, char* out, size_t n) { return std::snprintf(out, n, "%s", Utf8(s_folder).c_str()), (int)RA_OK; };
    h.setting = [](const RaHost*, const char*) -> const char* { return nullptr; };
    h.present = [](const RaHost*, const RaFrame*) { return s_pictures++, (int)RA_OK; };
    h.audio_push = [](const RaHost*, const RaAudioBlock*) { return s_sound++, (int)RA_OK; };
    h.pad = [](const RaHost*, uint32_t, RaPad* p) { return p->connected = 1, p->buttons = 0x1000, (int)RA_OK; };
    h.log = [](const RaHost*, RaLogLevel, const char*, const char*) {};
    h.notice = [](const RaHost*, RaNoticeKind, const char*, const char* text) {
        std::lock_guard g(s_lock);
        if (!std::strstr(text, "compiled code")) s_told += std::string(text) + "\n";   // (this console never has any)
    };
    return h;
}
const RaHost s_host = MakeHost();
bool Said(const char* what)
{
    std::lock_guard g(s_lock);
    return s_told.find(what) != std::string::npos;
}
bool Silent() { return !Said("\n"); }
void Forget()
{
    std::lock_guard g(s_lock);
    s_told.clear();
}
fs::path SaveFile() { return s_folder / (s_folder.filename() += ".sav"); }
uint32_t OnDisk()
{
    Bytes b;
    return SaveFile_Read(SaveFile(), b) ? Number(b) : 0;
}
int Files()   // the save, and what lies beside it
{
    int n = 0;
    for (const auto& e : fs::directory_iterator(s_folder)) n += e.path().filename().native().find(fs::path(".sav").native()) != fs::path::string_type::npos;
    return n;
}
void NewFolder(const fs::path& root, const char* name)
{
    s_folder = root / name;
    fs::create_directory(s_folder);
    std::FILE* f = SaveFile_Open(s_folder / kRetroGameFile, "wb");
    std::fputs("game", f);
    std::fclose(f);
    Forget();
}
void Fast(bool on)   // no waiting for real time
{
#ifdef _WIN32
    _putenv_s("RECOMP_RETRO_FAST", on ? "1" : "0");
#else
    setenv("RECOMP_RETRO_FAST", on ? "1" : "0", 1);
#endif
}
bool Wait(const std::function<bool()>& ready)   // a minute against a hang
{
    for (int i = 0; i < 60000 && !ready(); i++) Rest(1);
    return ready();
}

struct Session
{
    RaGame* game = nullptr;
    std::thread thread;

    Session()
    {
        const std::string dir = Utf8(s_folder);
        RaGameInfo info{};
        info.struct_size = sizeof(info);
        info.core = "core_madeup";
        info.install_dir = dir.c_str();
        char error[512] = {};
        s_begun = s_done = 0, s_runs = s_held = 0, s_pictures = 0;
        game = RetroFamily_Open(kDef, &s_host, &info, error, sizeof(error));
        if (!game) std::printf("FAILED: not opened: %s\n", error), std::exit(1);
        thread = std::thread([this] { RetroFamily_Start(game); });
    }
    // As a hub that ends the process right after stop: what isn't on the disk when stop returns is lost
    uint32_t Stop()
    {
        const int before = s_pictures, sound = s_sound;
        CHECK(RetroFamily_Stop(game) == RA_OK);
        const uint32_t n = OnDisk();
        CHECK(s_pictures - before <= 1 && s_sound - sound <= 1);   // (the one that was being made)
        thread.join();
        CHECK(OnDisk() == n);
        return n;
    }
    ~Session()
    {
        if (thread.joinable()) Stop();
        RetroFamily_Close(game);
    }
};

// ---- the watch by itself
void Watch()
{
    SaveWatch w(1200, 300);
    w.Begin(5);
    int written = 0, first = 0, second = 0;
    for (int i = 1; i <= 100; i++) written += w.Due(5);
    CHECK(written == 0);
    // one change: written once, after half a second
    for (int i = 1; i <= 100; i++)
        if (w.Due(6)) written++, first = i, w.Written(6);
    CHECK(written == 1 && first == 31);
    // one that fails is asked for again
    written = 0;
    for (int i = 1; i <= 2500; i++) written += w.Due(7);
    CHECK(written == 3);
    w.Written(7);
    // never at rest: after 20 seconds, then every five; and at the end at once
    uint64_t mark = 100;
    first = 0;
    for (int i = 1; i <= 1600; i++)
        if (w.Due(++mark)) (first ? second : first) = i, w.Written(mark);
    CHECK(first == 1200 && second == 1500);
    int runs = 0;
    CHECK(w.Rest([&] { return mark; }, [&] { runs++, mark++; }, 2000) == SaveWatch::End::Write && runs == 0);
    // one that saves again and again, twenty pictures long with pauses of two in it, and leaves ten between two saves: written in those
    // ten, while it runs and at the end
    {
        SaveWatch often(1200, 300);
        often.Begin(0);
        int at = 0, in_pause = 0, writes = 0;
        uint64_t m = 0;
        const auto picture = [&] { at = (at + 1) % 30, m += at < 20 && at % 3 == 0; };
        for (int i = 0; i < 6000; i++)
        {
            picture();
            if (often.Due(m)) writes++, in_pause += at >= 20, often.Written(m);
        }
        CHECK(writes >= 12 && in_pause == writes);
        while (at != 5) picture(), often.Due(m);
        CHECK(often.Rest([&] { return m; }, picture, 2000) == SaveWatch::End::Write && at >= 20);
    }
    // it did rest: from now on 20 seconds again
    w.Written(mark);
    for (int i = 0; i < 40; i++) w.Due(mark);
    written = 0;
    for (int i = 1; i <= 1100; i++) written += w.Due(++mark);
    CHECK(written == 0);
    // the end in the middle of a save: it runs on until 30 pictures after the last change
    w.Begin(mark);
    runs = 0;
    CHECK(w.Rest([&] { return mark; }, [&] { runs++; }, 2000) == SaveWatch::End::Nothing && runs == 0);
    int left = 10;
    w.Due(++mark);
    CHECK(w.Rest([&] { return mark; }, [&] { runs++, mark += left-- > 0; }, 2000) == SaveWatch::End::Write && runs == 40);
    w.Written(mark);
    // one that takes longer than there is time
    w.Due(++mark);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(w.Rest([&] { return mark; }, [&] { Rest(20), mark++; }, 300) == SaveWatch::End::Unfinished);
    CHECK(std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(300));
    // however many pictures there is time for: it isn't one that never rests because of that
    w.Begin(mark);
    w.Due(++mark);
    CHECK(w.Rest([&] { return mark; }, [&] { mark++; }, 200) == SaveWatch::End::Unfinished);
    // written although nothing changed (a save that still has to get to its place)
    w.Begin(9);
    w.Want();
    CHECK(w.Changed(9) && w.Rest([] { return 9; }, [] {}, 2000) == SaveWatch::End::Write);
}

void Stopped(const fs::path& root)
{
    NewFolder(root, "stopped");
    std::mt19937 random(std::random_device{}());
    int whole = 0, last = 0, middle = 0, unseen = 0;
    uint32_t before = 0;
    for (int i = 0; i < 24; i++)
    {
        Fast(i % 3 == 0);
        Session s;
        const int kind = i % 4;   // 1: stopped while paused, 2: right after a reset, 3: reset, then stopped a moment later
        CHECK(Wait([&] { return s_begun > before; }));
        std::this_thread::sleep_for(std::chrono::microseconds(random() % 400000));
        if (kind == 1) RetroFamily_Pause(s.game, 1), Rest(30);
        if (kind >= 2) RetroFamily_Reset(s.game);
        if (kind == 3) std::this_thread::sleep_for(std::chrono::microseconds(random() % 60000));
        middle += s_begun != s_done;
        const int runs = s_runs, seen = s_pictures;
        const uint32_t n = s.Stop();
        unseen += s_runs - runs > s_pictures - seen;
        whole += n != 0;
        last += n == s_done && n == s_begun;   // the save that had begun is there, and complete
        CHECK(n > before && s_held <= s_pictures);   // (no button is held while it runs on)
        before = std::max(before, n);
    }
    CHECK(whole == 24 && last == 24 && Files() == 1);
    std::printf("stopped 24 times, %u saves, %d times in the middle of one, %d times it ran on\n", before, middle, unseen);
    CHECK(Silent());
    Fast(false);
}

// Saves that are easily taken for something else: one that pauses for 20 pictures in the middle, and a steady one of 400 pictures. In
// play and at Stop the file is always whole
void Unusual(const fs::path& root)
{
    std::mt19937 random(std::random_device{}());
    Fast(true);
    for (const int kind : { 0, 1 })
    {
        NewFolder(root, kind ? "steady" : "gap");
        s_plan.Set(kind ? 400 : 20, 60, 0);
        s_plan.gap = kind ? 0 : 20;
        int wrong = 0;
        uint32_t before = 0;
        for (int i = 0; i < 24; i++)
        {
            Session s;
            CHECK(Wait([&] { return s_begun > before; }));
            for (const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(random() % 30000); std::chrono::steady_clock::now() < until;)
            {
                std::error_code ec;
                wrong += fs::exists(SaveFile(), ec) && !OnDisk();
            }
            const uint32_t n = s.Stop();
            wrong += !n || n != s_done || n != s_begun;
            before = std::max(before, n);
        }
        CHECK(!wrong);
    }
    s_plan.gap = 0;
    s_plan.Set(20, 40, 0);
    Fast(false);
    CHECK(Silent());
}

void TooLong(const fs::path& root)
{
    NewFolder(root, "toolong");
    {
        Session s;
        CHECK(Wait([] { return s_done >= 1; }));
    }
    const uint32_t good = OnDisk();
    CHECK(good && Silent());
    s_plan.Set(200, 40, 30);   // six seconds
    {
        Session s;
        CHECK(Wait([] { return s_runs > 20; }));
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(s.Stop() == good && s_begun == good + 1 && s_done == 0);
        CHECK(std::chrono::steady_clock::now() - t0 >= std::chrono::seconds(2) && Said("still saving"));
    }
    Forget();
    {   // a reset in the middle of it: the game finds the last whole save, and goes on from there
        Session s;
        CHECK(Wait([] { return s_runs > 20; }));
        s_plan.shorter = true;
        RetroFamily_Reset(s.game);
        CHECK(Wait([] { return Said("still saving"); }));
        const int runs = s_runs;
        CHECK(Wait([&] { return s_runs > runs + 20; }));   // (its first save, and quiet)
        RetroFamily_Pause(s.game, 1);
        Rest(100);
        CHECK(Number(s_memory) == good + 1);
        CHECK(s.Stop() == good + 1);
    }
    s_plan.Set(20, 40, 0);
}

void NeverRests(const fs::path& root)
{
    NewFolder(root, "never");
    Fast(true);
    s_plan.Set(1, 0, 0);
    {
        Session s;
        CHECK(Wait([] { return OnDisk() > 0; }));
        CHECK(s_runs >= 1199);
        const uint32_t first = OnDisk();
        CHECK(Wait([&] { return OnDisk() > first; }));
        CHECK(s.Stop() == s_done);   // (as it was at the end, not as it was up to five seconds before)
    }
    Fast(false);
    s_plan.Set(20, 40, 0);
    CHECK(Silent());
}

void Refused(const fs::path& root)
{
    NewFolder(root, "refused");
    {
        Session s;
        CHECK(Wait([] { return s_done >= 1; }));
    }
    uint32_t good = OnDisk();
    // a full disk
    g_saveFileFailClose = [](const fs::path&) { return true; };
    {
        Session s;
        CHECK(Wait([&] { return s_done > good; }));
        CHECK(s.Stop() == good && Files() == 1 && Said("full"));
    }
    g_saveFileFailClose = nullptr;
    Forget();
    // another program has the save open: the new one stays beside it, and is the save at the next start
    g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.extension() == ".sav"; };
    uint32_t blocked = 0;
    {
        Session s;
        CHECK(Wait([&] { return s_done > good; }));
        CHECK(s.Stop() == good && Files() == 2 && Said("another program"));
        blocked = s_done;
    }
    Forget();
    // blocked, and stopped in the middle of a save: running on and waiting for the other program take two seconds together. The first
    // save takes six seconds and isn't through; the second one is after a second and a half, then half a second is left to wait
    for (const int length : { 200, 50 })
    {
        s_plan.Set(length, 1000, 30);
        Session s;
        CHECK(Wait([] { return s_runs > 3; }));
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(RetroFamily_Stop(s.game) == RA_OK);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(ms >= 1500 && ms < 2800);
        if (s_done) blocked = s_done;
    }
    s_plan.Set(20, 40, 0);
    CHECK(OnDisk() == good && Files() == 2);
    Forget();
    {   // still blocked: the game goes on from the newer one all the same
        Session s;
        CHECK(Said("newer save"));
        CHECK(Wait([&] { return s_done == blocked + 1; }));
        g_saveFileFailRename = nullptr;
        CHECK(s.Stop() == s_done && Files() == 1);
        good = s_done;
    }
    Forget();
    {
        Session s;
        CHECK(Wait([&] { return s_done == good + 1; }));
    }
    CHECK(Silent());
}

// ---- this program a second time, ended by force
#ifdef _WIN32
typedef HANDLE Process;
Process Start(const fs::path& folder)
{
    wchar_t self[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, self, MAX_PATH * 4);
    std::wstring line = L"\"" + std::wstring(self) + L"\" --play \"" + folder.wstring() + L"\"";
    STARTUPINFOW si = {};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(self, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return nullptr;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}
bool Runs(Process p) { return WaitForSingleObject(p, 0) == WAIT_TIMEOUT; }
void End(Process p)
{
    TerminateProcess(p, 9);
    WaitForSingleObject(p, INFINITE);
    CloseHandle(p);
}
#else
typedef pid_t Process;
Process Start(const fs::path& folder)
{
    const pid_t p = fork();
    if (p) return p;
    execl("/proc/self/exe", "save_rest_test", "--play", folder.c_str(), (char*)nullptr);
    _exit(127);
}
bool Runs(Process p)
{
    siginfo_t info{};
    return waitid(P_PID, (id_t)p, &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == 0;
}
void End(Process p)
{
    kill(p, SIGKILL);
    waitpid(p, nullptr, 0);
}
#endif
int PlayOn(const fs::path& folder)
{
    s_folder = folder;
    Fast(true);
    s_plan.Set(3, 34, 0);
    Session s;
    s.thread.join();
    return 1;
}
void Ended(const fs::path& root)
{
    NewFolder(root, "ended");
    std::mt19937 random(std::random_device{}());
    int whole = 0, forward = 0;
    uint32_t last = 0;
    for (int i = 0; i < 24; i++)
    {
        const Process p = Start(s_folder);
        bool read = true;
        uint32_t now = last;
        for (int t = 0; t < 60000 && now <= last && Runs(p); t++)
        {
            Rest(1);
            std::error_code ec;
            if (fs::exists(SaveFile(), ec)) now = OnDisk(), read = read && now && now >= last;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(random() % 60000));
        CHECK(Runs(p));
        End(p);
        now = OnDisk();
        whole += now && read;
        forward += now > last;
        last = std::max(last, now);
    }
    CHECK(whole == 24 && forward == 24);
    std::printf("ended 24 times, %u saves\n", last);
}
}   // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    if (argc == 3 && fs::path(argv[1]) == fs::path("--play")) return PlayOn(argv[2]);
    if (argc != 1) return std::printf("this test takes no arguments\n"), 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const fs::path root = NewRunFolder(u8"recomparch_save_rest_test_\u00e9");
    Watch();
    Stopped(root);
    Unusual(root);
    TooLong(root);
    NeverRests(root);
    Refused(root);
    Ended(root);
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed != 0;
}
