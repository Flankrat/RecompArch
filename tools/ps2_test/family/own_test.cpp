// SPDX-License-Identifier: GPL-3.0-or-later
//
// recomparch_ps2_family_test without a program: small PlayStation 2 programs put together here, played through the family's library as the hub
// does it, and ended, paused and reset at bad moments. What must hold: a save is never lost and never half, Stop always ends the program, and
// a broken program gets a sentence and no crash.
#include "own_test.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../ps2_disc.h"
#include "ps2/memory_card.h"
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

namespace fs = std::filesystem;
namespace
{
using Clock = std::chrono::steady_clock;
std::mutex g_lock;
int g_checks = 0, g_failed = 0;
fs::path g_code; // where the programs' translated code lies; "": they are interpreted
std::string CodeOf(const fs::path& program)
{
#if defined(_WIN32)
    const char* const ending = ".dll";
#else
    const char* const ending = ".so";
#endif
    const fs::path code = g_code / (program.stem().string() + ending);
    std::error_code ec;
    return !g_code.empty() && fs::exists(code, ec) ? code.string() : "";
}
void Check(bool ok, const std::string& what)
{
    std::lock_guard<std::mutex> l(g_lock);
    g_checks++;
    if (!ok)
        g_failed++, std::printf("FAILED: %s\n", what.c_str()), std::fflush(stdout);
}

// --- the programs ---
class Writer
{
public:
    static constexpr uint32_t CODE = 0x100000, PACKET = 0x200000, LIST = 0x200080, ARGS = 0x200100, ANSWER = 0x200300, BLOCK = 0x210000, FILL = 0x280000;
    void Add(uint32_t w) { code_.push_back(w); }
    void Load(uint32_t r, uint32_t v) { Add(Imm(0x0F, 0, r, v >> 16)), Add(Imm(0x0D, r, r, v)); }
    void Move(uint32_t to, uint32_t from) { Add(from << 21 | to << 11 | 0x25); }
    void Call(uint32_t number) { Add(Imm(9, 0, 3, number)), Add(0x0C); }
    void Put(uint32_t address, uint32_t v) { Load(8, address), Load(9, v), Add(Imm(0x2B, 8, 9, 0)); }
    void PutReg(uint32_t address, uint32_t r) { Load(8, address), Add(Imm(0x2B, 8, r, 0)); }
    uint32_t Here() const { return CODE + (uint32_t)code_.size() * 4; }
    void Jump(uint32_t to) { Add(0x08000000 | (to >> 2 & 0x3FFFFFF)), Add(0); }
    void Until(uint32_t address) // nothing up to there
    {
        while (Here() < address)
            Add(0);
    }
    void Wait(uint32_t rounds) { Load(9, rounds), Add(Imm(9, 9, 9, 0xFFFF)), Add(Imm(5, 9, 0, 0xFFFE)), Add(0); } // 3 cycles each
    static uint32_t Imm(uint32_t op, uint32_t rs, uint32_t rt, uint32_t v) { return op << 26 | rs << 21 | rt << 16 | (v & 0xFFFF); }
    // A call of the I/O side's file service (the first of its servers); its answer lies at ANSWER at once.
    void Files(uint32_t function)
    {
        const uint32_t packet[][2] = {{8, 0x8000000A}, {20, 0x200400}, {32, function}, {36, 0x200}, {40, ANSWER}, {44, 16}, {48, 0}, {52, 0x8000}};
        for (const auto& [at, v] : packet)
            Put(PACKET + at, v);
        const uint32_t list[] = {ARGS, 0x2000, 0x200, 0, PACKET, 0x1000, 64, 4};
        for (uint32_t k = 0; k < 8; k++)
            Put(LIST + k * 4, list[k]);
        Load(4, LIST), Load(5, 2), Call(119);
    }
    void Text(uint32_t at, std::string text)
    {
        text.resize((text.size() + 4) & ~3u);
        for (uint32_t k = 0; k < text.size(); k += 4)
        {
            uint32_t w;
            std::memcpy(&w, &text[k], 4), Put(at + k, w);
        }
    }
    void Name(uint32_t at) { Put(at, 0x3A30636D), Put(at + 4, 0x5641532F), Put(at + 8, 0x45); } // "mc0:/SAVE"
    // --- drawing ---
    static constexpr uint32_t DRAWN = 0x211000, SHAPES = 0x212000, SHAPE_COUNT = 400; // two packets for the graphics chip, one register to a row
    void Row(uint32_t at, uint64_t v, uint32_t reg)
    {
        std::memcpy(&data_[at - PACKET], &v, 8), std::memcpy(&data_[at - PACKET + 8], &reg, 4);
    }
    uint32_t Rows(uint32_t at, const std::vector<std::pair<uint32_t, uint64_t>>& rows) // which register, and what goes into it; how many groups of 16 bytes
    {
        Row(at, rows.size() | 1 << 15 | 1ull << 60, 0xE);
        for (size_t k = 0; k < rows.size(); k++)
            Row(at + 16 + (uint32_t)k * 16, rows[k].second, rows[k].first);
        return (uint32_t)rows.size() + 1;
    }
    // A transfer, and until it is over
    void Transfer(uint32_t channel, uint32_t at, uint32_t groups, uint32_t how)
    {
        Put(channel + 0x10, at), Put(channel + 0x20, groups), Put(channel, how);
        Load(8, channel), Add(Imm(0x23, 8, 9, 0)), Add(Imm(0x0C, 9, 9, 0x100)), Add(Imm(5, 9, 0, 0xFFFD)), Add(0);
    }
    // A small picture is painted black, painted in the colour of r10, and fetched to FILL: if the chip leaves any of that out, what is saved isn't of one
    // colour. Then hundreds of shapes, so that the chip is still at work while the program writes to the card (small ones: how much it draws in a half
    // picture has a limit, FIELD_PIXELS).
    void Draw()
    {
        constexpr uint64_t OFFSET = 0, TEST = 1 << 16 | 1 << 17, NO_DEPTH = 1ull << 32;
        std::vector<std::pair<uint32_t, uint64_t>> shapes = {{0x4C, 64 | 10 << 16}, {0x4E, NO_DEPTH}, {0x18, OFFSET}, {0x40, 639ull << 16 | 447ull << 48}, {0x47, TEST}, {0, 3 | 1 << 3}};
        for (uint32_t n = 0; n < SHAPE_COUNT; n++)
            for (uint32_t corner = 0; corner < 3; corner++)
                shapes.push_back({1, 0x80000000u | (n * 7919 + corner * 0x7F3F)}),
                    shapes.push_back({5, ((n * 37 % 560 + (corner == 1) * 20) * 16) | (uint64_t)((n * 53 % 380 + (corner == 2) * 20) * 16) << 16});
        const uint32_t many = Rows(SHAPES, shapes);
        const std::vector<std::pair<uint32_t, uint64_t>> drawn = {{0x4C, 1 << 16}, {0x4E, NO_DEPTH}, {0x18, OFFSET}, {0x40, 63ull << 16 | 31ull << 48}, {0x47, TEST}, {0, 6},
            {1, 0}, {5, 0}, {5, 64 * 16 | 32 * 16 << 16}, {1, 0}, {5, 0}, {5, 64 * 16 | 32 * 16 << 16}, {0x50, 1 << 16}, {0x51, 0}, {0x52, 64 | 32ull << 32}, {0x53, 1}};
        const uint32_t few = Rows(DRAWN, drawn);
        Put(0x1000E000, 1), PutReg(DRAWN + 16 + 9 * 16, 10);
        Transfer(0x1000A000, DRAWN, few, 0x101);
        Put(0x12001040, 1), Put(0x10003C00, 1 << 23);
        Transfer(0x10009000, FILL, 512, 0x100);
        Put(0x10003C00, 0), Put(0x12001040, 0);
        Transfer(0x1000A000, SHAPES, many, 0x101);
    }
    // Writes the save, 20 pieces of 8 KB; every byte is the round's number (r22). Files: 0 open, 1 close, 3 write, 6 remove.
    // `drawn`: each piece is a picture that the graphics chip has just drawn.
    void Save(uint32_t rounds_between, bool whole = true, bool drawn = false)
    {
        Put(ARGS, 0x603), Name(ARGS + 4), Files(0), Load(8, ANSWER), Add(Imm(0x23, 8, 20, 0)); // r20: the file
        Add(Imm(0x0C, 22, 10, 0xFF)), Add(10u << 16 | 11u << 11 | 8 << 6), Add(10u << 21 | 11u << 16 | 10u << 11 | 0x25), Add(10u << 16 | 11u << 11 | 16 << 6),
            Add(10u << 21 | 11u << 16 | 10u << 11 | 0x25);
        if (!drawn)
            Load(8, FILL), Load(9, 2048), Add(Imm(0x2B, 8, 10, 0)), Add(Imm(9, 8, 8, 4)), Add(Imm(9, 9, 9, 0xFFFF)), Add(Imm(5, 9, 0, 0xFFFC)), Add(0);
        Add(Imm(9, 0, 21, whole ? PIECES : PIECES / 2));
        const uint32_t piece = Here();
        if (drawn)
            Draw();
        PutReg(ARGS, 20), Put(ARGS + 4, FILL), Put(ARGS + 8, 8192), Put(ARGS + 12, 0), Files(3);
        Wait(rounds_between), Add(Imm(9, 21, 21, 0xFFFF)), Add(Imm(4, 21, 0, 3)), Add(0), Jump(piece);
        if (whole)
            PutReg(ARGS, 20), Files(1);
    }
    static constexpr uint32_t PIECES = 20;
    void Write(const fs::path& file) const
    {
        std::vector<uint8_t> f(0x1000);
        const auto word = [&](size_t at, uint32_t v) { std::memcpy(&f[at], &v, 4); };
        const uint32_t size = (uint32_t)code_.size() * 4;
        std::memcpy(&f[0], "\x7F" "ELF\1\1\1", 7);
        word(16, 2 | 8 << 16), word(20, 1), word(24, CODE), word(28, 52), word(36, 0x20924001), word(40, 52 | 32 << 16), word(44, 2 | 40 << 16);
        const uint32_t parts[2][4] = {{0x1000, CODE, size, 5}, {0x1000 + size, PACKET, 0x20000, 6}};
        for (uint32_t k = 0; k < 2; k++)
        {
            const uint32_t head[] = {1, parts[k][0], parts[k][1], parts[k][1], parts[k][2], parts[k][2], parts[k][3], 16};
            std::memcpy(&f[52 + k * 32], head, 32);
        }
        f.insert(f.end(), (const uint8_t*)code_.data(), (const uint8_t*)code_.data() + size);
        std::vector<uint8_t> data = data_;
        data[BLOCK - PACKET + 4] = 1; // (a semaphore that counts to one)
        f.insert(f.end(), data.begin(), data.end());
        std::ofstream(file, std::ios::binary).write((const char*)f.data(), (std::streamsize)f.size());
    }

private:
    std::vector<uint32_t> code_;
    std::vector<uint8_t> data_ = std::vector<uint8_t>(0x20000); // what lies from PACKET on
};

// --- a host for one game; several can play side by side ---
struct Host
{
    RaHost host{};
    std::string saves;
    std::atomic<uint64_t> pictures{0};
    std::mutex lock;
    std::string said; // everything logged and told
    int notices = 0;
    std::thread::id console; // who asks for buttons, shows pictures, stops the motors ...: always the same thread, the console's
    std::atomic<int> strangers{0};
    void Seen()
    {
        std::lock_guard<std::mutex> l(lock);
        if (console == std::thread::id())
            console = std::this_thread::get_id();
        strangers += console != std::this_thread::get_id();
    }
};
Host& Of(const RaHost* h) { return *reinterpret_cast<Host*>(const_cast<RaHost*>(h)); }
class Game
{
public:
    Game(const RaFamily* family, const fs::path& program, const fs::path& saves) : family_(family)
    {
        fs::create_directories(saves);
        h_.saves = saves.string();
        RaHost& r = h_.host;
        r.struct_size = sizeof r, r.abi = RA_FAMILY_ABI;
        r.path = [](const RaHost* h, RaPathKind, char* out, size_t size) { return std::snprintf(out, size, "%s", Of(h).saves.c_str()) < (int)size ? RA_OK : RA_ERR_ARGS; };
        r.setting = [](const RaHost*, const char*) -> const char* { return nullptr; };
        r.present = [](const RaHost* h, const RaFrame*) { return Of(h).Seen(), Of(h).pictures++, RA_OK; };
        r.frame_target = [](const RaHost*, RaFrameTarget* t) { return t->width = 640, t->height = 480, RA_OK; };
        r.audio_push = [](const RaHost* h, const RaAudioBlock*) { return Of(h).Seen(), RA_OK; };
        r.pad = [](const RaHost* h, uint32_t port, RaPad* out) { return Of(h).Seen(), out->connected = port == 0, RA_OK; };
        r.rumble = [](const RaHost* h, uint32_t, uint16_t, uint16_t) { return Of(h).Seen(), RA_OK; }; // (a pause does this first)
        r.log = [](const RaHost* h, RaLogLevel, const char*, const char* text) { std::lock_guard<std::mutex> l(Of(h).lock); Of(h).said += std::string(text) + "\n"; };
        r.notice = [](const RaHost* h, RaNoticeKind, const char*, const char* text) { std::lock_guard<std::mutex> l(Of(h).lock); Of(h).said += std::string("NOTICE ") + text + "\n", Of(h).notices++; };
        RaGameInfo info{};
        const std::string file = program.string();
        info.struct_size = sizeof info, info.game_id = "", info.console = "ps2", info.core = "", info.install_dir = "", info.disc_image = file.c_str();
        const std::string code = CodeOf(program);
        info.game_code_lib = code.c_str();
        char why[500] = "";
        game_ = family->open(&r, &info, why, sizeof why);
        if (!game_)
        {
            ended_ = true;
            Check(false, program.string() + " isn't opened: " + why);
            return;
        }
        thread_ = std::thread([this] {
            result = family_->start(game_);
            std::lock_guard<std::mutex> l(h_.lock);
            ended_ = true, changed_.notify_all();
        });
    }
    ~Game()
    {
        if (game_ && !WaitForEnd(0))
            Stop("at the end");
        if (thread_.joinable())
            thread_.join();
        Check(!h_.strangers, "only the console's own thread stands still, shows and plays; another one did " + std::to_string(h_.strangers) + " times");
    }
    bool WaitForPictures(uint64_t n)
    {
        for (const auto until = Clock::now() + std::chrono::seconds(60); h_.pictures < n && Clock::now() < until && !WaitForEnd(0);)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return h_.pictures >= n;
    }
    bool WaitForEnd(double seconds)
    {
        std::unique_lock<std::mutex> l(h_.lock);
        return changed_.wait_for(l, std::chrono::duration<double>(seconds), [&] { return ended_; });
    }
    double Stop(const std::string& what) // how long it took
    {
        const auto begin = Clock::now();
        const int answer = family_->stop(game_);
        const double took = std::chrono::duration<double>(Clock::now() - begin).count();
        Check(answer == RA_OK, what + ": Stop works (after " + std::to_string(took) + " s)");
        if (!WaitForEnd(20)) // the thread can't be ended from here, so neither can this test
            std::printf("FAILED: %s: the program goes on after Stop\n%s", what.c_str(), h_.said.c_str()), std::fflush(stdout), std::_Exit(1);
        return took;
    }
    bool Pause(bool on)
    {
        bool is = family_->pause(game_, on) == RA_OK;
        for (int n = 0; n < 1000 && (family_->state(game_) == RA_STATE_PAUSED) != on; n++) // (going on takes a moment)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return is && (family_->state(game_) == RA_STATE_PAUSED) == on;
    }
    bool Paused() const { return family_->state(game_) == RA_STATE_PAUSED; }
    bool WaitForWords(const char* words)
    {
        for (int n = 0; n < 5000 && Said().find(words) == std::string::npos; n++)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return Said().find(words) != std::string::npos;
    }
    void Reset() { family_->reset(game_); }
    uint64_t Pictures() const { return h_.pictures; }
    std::string Said()
    {
        std::lock_guard<std::mutex> l(h_.lock);
        return h_.said;
    }
    int Notices() const { return h_.notices; }
    int result = 99;

private:
    const RaFamily* family_;
    Host h_;
    RaGame* game_ = nullptr;
    std::condition_variable changed_;
    bool ended_ = false;
    std::thread thread_;
};

// What the save on a card is: its round, -1 no save, -2 not whole.
int RoundOf(const fs::path& saves)
{
    ps2::MemoryCard card;
    std::string why;
    const fs::path copy = saves / "looked_at.ps2"; // (never the program's own file)
    std::error_code ec;
    if (!fs::exists(saves / "memory_card_1.ps2"))
        return -1;
    fs::copy_file(saves / "memory_card_1.ps2", copy, fs::copy_options::overwrite_existing, ec);
    if (ec || !card.Insert(copy, why))
        return -2;
    ps2::MemoryCard::Entry e;
    if (card.Info("/SAVE", e) != 0)
        return -1;
    std::vector<uint8_t> d(e.length);
    const int32_t f = card.Open("/SAVE", ps2::MemoryCard::READ), n = card.Read(f, d.data(), e.length);
    if (e.length != Writer::PIECES * 8192 || n != (int32_t)e.length || std::any_of(d.begin(), d.end(), [&](uint8_t b) { return b != d[0]; }))
    {
        std::string bytes; // the first of each piece
        for (size_t k = 0; k < d.size(); k += 8192)
            bytes += " " + std::to_string(d[k]);
        std::lock_guard<std::mutex> l(g_lock);
        std::printf("%s: %u bytes, %d read:%s\n", saves.string().c_str(), (uint32_t)e.length, n, bytes.c_str());
        return -2;
    }
    return d[0];
}
// A program played in a process of its own, which can be ended at any moment without a word, as by a crash or a power cut.
class Process
{
public:
    explicit Process(const std::vector<std::string>& command)
    {
#if defined(_WIN32)
        std::string line;
        for (const std::string& a : command)
            line += (line.empty() ? "\"" : " \"") + a + "\"";
        STARTUPINFOA start{};
        start.cb = sizeof start;
        started_ = CreateProcessA(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &start, &process_);
#else
        std::vector<char*> args;
        for (const std::string& a : command)
            args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        posix_spawn_file_actions_t quiet;
        posix_spawn_file_actions_init(&quiet), posix_spawn_file_actions_addopen(&quiet, 1, "/dev/null", 1 /* O_WRONLY */, 0);
        started_ = posix_spawn(&process_, args[0], &quiet, nullptr, args.data(), environ) == 0;
        posix_spawn_file_actions_destroy(&quiet);
#endif
    }
    bool Kill() // false: it wasn't running any more
    {
        if (!started_)
            return false;
        started_ = false;
#if defined(_WIN32)
        const bool ran = WaitForSingleObject(process_.hProcess, 0) == WAIT_TIMEOUT && TerminateProcess(process_.hProcess, 9);
        WaitForSingleObject(process_.hProcess, INFINITE);
        CloseHandle(process_.hThread), CloseHandle(process_.hProcess);
        return ran;
#else
        kill(process_, SIGKILL);
        int how = 0;
        waitpid(process_, &how, 0);
        return WIFSIGNALED(how) && WTERMSIG(how) == SIGKILL;
#endif
    }
    ~Process() { Kill(); }

private:
    bool started_ = false;
#if defined(_WIN32)
    PROCESS_INFORMATION process_{};
#else
    pid_t process_ = 0;
#endif
};
} // namespace

int OwnTests(const RaFamily* family, const std::string& self, const std::string& library, const std::string& code, bool only_write)
{
    if (!only_write)
        g_code = code;
    const fs::path at = fs::temp_directory_path() / ("recomparch_ps2_family_" + std::to_string(Clock::now().time_since_epoch().count()));
    fs::create_directories(at);
    const auto program = [&](const std::string& name, const auto& write) {
        Writer w;
        write(w);
        w.Write(at / (name + ".elf"));
        return at / (name + ".elf");
    };
    // --- saving, and the player ends, resets or pauses it at any moment ---
    // `always`: one save after the other. `replaces`: deletes the old save, waits a third of a second, writes the new one, rests.
    const fs::path always = program("always", [](Writer& w) {
        w.Add(Writer::Imm(9, 0, 22, 1));
        const uint32_t top = w.Here();
        w.Save(20000), w.Add(Writer::Imm(9, 22, 22, 1)), w.Jump(top);
    });
    const fs::path replaces = program("replaces", [](Writer& w) {
        w.Add(Writer::Imm(9, 0, 22, 1)), w.Save(1);
        const uint32_t top = w.Here();
        w.Add(Writer::Imm(9, 22, 22, 1)), w.Name(Writer::ARGS), w.Files(6), w.Wait(1600000), w.Save(20000), w.Wait(3000000), w.Jump(top);
    });
    // `always` and `replaces` with a graphics chip at work: what is saved are pictures it has just drawn.
    const fs::path draws = program("draws", [](Writer& w) {
        w.Add(Writer::Imm(9, 0, 22, 1));
        const uint32_t top = w.Here();
        w.Save(20000, true, true), w.Add(Writer::Imm(9, 22, 22, 1)), w.Jump(top);
    });
    const fs::path redraws = program("redraws", [](Writer& w) {
        w.Add(Writer::Imm(9, 0, 22, 1)), w.Save(1, true, true);
        const uint32_t top = w.Here();
        w.Add(Writer::Imm(9, 22, 22, 1)), w.Name(Writer::ARGS), w.Files(6), w.Draw(), w.Wait(1600000), w.Save(20000, true, true);
        for (int n = 0; n < 20; n++) // (it rests, but the chip doesn't)
            w.Draw(), w.Wait(150000);
        w.Jump(top);
    });
    // One whole save, the next one half: then the program falls over, or stands still for good.
    const auto half = [](bool falls) {
        return [falls](Writer& w) {
            w.Add(Writer::Imm(9, 0, 22, 1)), w.Save(1), w.Add(Writer::Imm(9, 22, 22, 1)), w.Save(1, false);
            if (falls)
                w.Call(1999); // (no such system call)
            w.Jump(w.Here());
        };
    };
    const fs::path falls = program("falls", half(true)), stands = program("stands", half(false));
    // A loop that writes one of its own instructions anew every round and never ends.
    const fs::path changes = program("changes", [](Writer& w) {
        w.Load(8, Writer::CODE + 64), w.Load(10, Writer::Imm(9, 11, 11, 1)), w.Until(Writer::CODE + 48);
        w.Add(Writer::Imm(0x2B, 8, 10, 0)), w.Add(Writer::Imm(0x0E, 10, 10, 2)), w.Until(Writer::CODE + 64);
        w.Add(Writer::Imm(9, 11, 11, 1)), w.Jump(Writer::CODE + 48);
    });
    if (only_write)
    {
        fs::create_directories(code);
        for (const fs::path& p : {always, replaces, draws, redraws, falls, stands, changes})
            fs::copy_file(p, fs::path(code) / p.filename(), fs::copy_options::overwrite_existing);
        fs::remove_all(at);
        return std::printf("the programs are in %s\n", code.c_str()), 0;
    }
    std::vector<std::thread> side;
    for (int lane = 0; lane < 12; lane++) // (the last six are the first six again, but drawing, and paused in between)
        side.emplace_back([&, which = lane] {
            const fs::path saves = at / ("saves" + std::to_string(which));
            const bool drawing = which >= 6, replace = which & 1;
            const int lane = which % 6;
            int before = -1, whole = 0;
            for (int n = 0; n < 5; n++)
            {
                const std::string what = std::string(drawing ? "drawing, " : "") + (replace ? "replaces" : "always") + ", lane " + std::to_string(lane) + ", time " + std::to_string(n);
                {
                    Game g(family, drawing ? replace ? redraws : draws : replace ? replaces : always, saves);
                    g.WaitForPictures(2 + lane + n * 3);
                    for (int k = 0; drawing && k < 6; k++) // the chip may be in the middle of anything
                    {
                        Check(g.Pause(true), what + ": is paused");
                        const uint64_t was = g.Pictures();
                        std::this_thread::sleep_for(std::chrono::milliseconds(3));
                        Check(g.Paused() && g.Pictures() == was, what + ": stands still");
                        Check(g.Pause(false), what + ": and goes on");
                        g.WaitForPictures(g.Pictures() + 1);
                    }
                    if (drawing && n == 4)
                        g.Pause(true); // (and is ended out of the pause)
                    if (lane >= 4) // a reset first; the last lane stops right behind it
                        g.Reset();
                    if (lane == 4)
                        g.WaitForPictures(g.Pictures() + 2 + n);
                    const double took = g.Stop(what);
                    Check(took < 4.5, what + ": Stop took " + std::to_string(took) + " s");
                }
                const int now = RoundOf(saves);
                Check(now != -2 && (now > 0 || before < 0), what + ": the save is " + (now == -2 ? "not whole" : now == -1 ? "gone" : "round " + std::to_string(now)));
                before = now, whole += now > 0;
            }
            Check(whole >= 3, "lane " + std::to_string(which) + ": there were saves: " + std::to_string(whole));
        });
    for (std::thread& t : side)
        t.join();
    // --- the same, but nobody says stop: the process is gone from one moment to the next, eight times six times ---
    side.clear();
    for (int lane = 0; lane < 8; lane++)
        side.emplace_back([&, lane] {
            const fs::path program_file = lane < 4 ? lane & 1 ? replaces : always : lane & 1 ? redraws : draws, saves = at / ("killed" + std::to_string(lane));
            uint32_t random = 12345u + (uint32_t)lane * 777;
            for (int n = 0; n < 6; n++)
            {
                const std::string what = "killed, lane " + std::to_string(lane) + ", time " + std::to_string(n);
                std::vector<std::string> command = {self, library, program_file.string(), "--saves", saves.string()};
                if (const std::string c = CodeOf(program_file); !c.empty())
                    command.push_back("--code"), command.push_back(c);
                Process p(command);
                for (int k = 0; k < 6000 && !fs::exists(saves / "memory_card_1.ps2"); k++) // (the first save has to be there once)
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                random = random * 1103515245u + 12345u;
                std::this_thread::sleep_for(std::chrono::milliseconds(200 + random / 65536 % 900));
                Check(p.Kill(), what + ": it was running");
                const int now = RoundOf(saves);
                Check(now > 0, what + ": the save is " + (now == -2 ? "not whole" : "gone"));
            }
        });
    for (std::thread& t : side)
        t.join();
    {   // Paused between the deletion and the new save, and then the computer goes off: the card's file still has the old one.
        const fs::path saves = at / "paused";
        Game g(family, replaces, saves);
        bool in_the_gap = false;
        for (int n = 0; n < 40 && !in_the_gap; n++)
        {
            g.WaitForPictures(g.Pictures() + 1);
            Check(g.Pause(true), "paused");
            const uint64_t was = g.Pictures();
            const int now = RoundOf(saves);
            Check(now != -2 && (now > 0 || n < 20), "paused: the card's file is whole: " + std::to_string(now));
            in_the_gap = n >= 20;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            Check(g.Pictures() == was, "paused: it stands still");
            Check(g.Pause(false), "and goes on");
        }
        g.Pause(true), g.Stop("while it is paused");
        Check(RoundOf(saves) > 0, "ended while it was paused: the save is whole");
    }
    for (const bool crash : {true, false}) // ended in the middle of its second save, by itself or by the player
    {
        const std::string what = crash ? "falls over while it saves" : "stands still while it saves";
        const fs::path saves = at / (crash ? "falls" : "stands");
        Game g(family, crash ? falls : stands, saves);
        if (crash)
            Check(g.WaitForEnd(20) && g.result != RA_OK, what + ": the game ends: " + g.Said());
        else
            g.WaitForPictures(120), Check(g.Stop(what) < 4.5, what + ": ends in time");
        Check(RoundOf(saves) == 1 && g.Said().find("as it was before") != std::string::npos, what + ": the first save is there: " + std::to_string(RoundOf(saves)) + "\n" + g.Said());
    }
    {
        Game g(family, changes, at / "changes");
        g.WaitForPictures(5);
        g.Reset();
        Check(g.WaitForWords("started again") && g.WaitForPictures(g.Pictures() + 3), "a loop that changes itself: can be reset");
        Check(g.Stop("a loop that changes itself") < 1.5, "a loop that changes itself: ends in time");
    }
#if defined(_WIN32)
    {   // another program has the card's file open and lets nobody else near it
        const fs::path saves = at / "held", card = saves / "memory_card_1.ps2";
        {
            Game g(family, always, saves);
            for (int n = 0; n < 4000 && !fs::exists(card); n++)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            HANDLE held = INVALID_HANDLE_VALUE;
            for (int n = 0; n < 200 && held == INVALID_HANDLE_VALUE; n++, Sleep(5))
                held = CreateFileW(card.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            Check(held != INVALID_HANDLE_VALUE, "the card's file is held");
            g.WaitForPictures(g.Pictures() + 90);
            const double took = g.Stop("the card's file is held");
            Check(took < 4.5, "the card's file is held: Stop took " + std::to_string(took) + " s");
            Check(g.Said().find("kept beside it") != std::string::npos, "the player hears it: " + g.Said());
            CloseHandle(held);
        }
        const int was = RoundOf(saves);
        ps2::MemoryCard next;
        std::string why;
        Check(next.Insert(card, why) && !next.note.empty() && next.Eject() && was > 0 && RoundOf(saves) > was, "the next start puts the newer card in its place");
    }
#endif
    // --- programs that hang where nobody else has a turn ---
    for (const bool handler : {true, false})
    {
        const std::string what = handler ? "a hanging interrupt handler" : "a hanging system call of its own";
        const fs::path p = program(handler ? "handler" : "own", [&](Writer& w) {
            w.Jump(Writer::CODE + 32), w.Until(Writer::CODE + 16), w.Jump(Writer::CODE + 16), w.Until(Writer::CODE + 32);
            w.Load(4, handler ? 2 : 80), w.Load(5, Writer::CODE + 16), w.Load(6, 0), w.Load(7, 0), w.Call(handler ? 16 : 116);
            w.Load(4, 2), w.Call(handler ? 20 : 80), w.Jump(w.Here());
        });
        Game g(family, p, at / "hangs");
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        Check(g.Pause(true), what + ": can be paused"), Check(g.Pause(false), what + ": and goes on");
        g.Reset();
        Check(g.WaitForWords("started again"), what + ": can be reset");
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        Check(g.Stop(what) < 4.5, what + ": ends in time");
    }
    // --- programs that want too much ---
    {
        const fs::path p = program("recursion", [](Writer& w) {
            w.Jump(Writer::CODE + 32), w.Until(Writer::CODE + 16), w.Call(80), w.Add(0x03E00008), w.Add(0), w.Until(Writer::CODE + 32);
            w.Load(4, 80), w.Load(5, Writer::CODE + 16), w.Call(116), w.Call(80), w.Jump(w.Here());
        });
        Game g(family, p, at / "wants");
        Check(g.WaitForEnd(20) && g.result != RA_OK && g.Notices() == 1 && g.Said().find("without end") != std::string::npos, "calls inside calls end with a sentence: " + g.Said());
    }
    for (const uint32_t call : {32u, 64u, 16u}) // threads, semaphores, handlers, until one is refused: then the program ends by itself
    {
        const fs::path p = program("many", [&](Writer& w) {
            const uint32_t top = w.Here();
            w.Load(4, Writer::BLOCK), w.Load(5, Writer::CODE), w.Load(6, 0), w.Load(7, 0), w.Call(call), w.Add(0x04400000 | 2u << 21 | 3), w.Add(0), w.Jump(top), w.Call(4);
        });
        Game g(family, p, at / "wants");
        Check(g.WaitForEnd(20) && g.result == RA_OK && !g.Notices(), "call " + std::to_string(call) + " without end is refused in the end: " + g.Said());
    }
    {   // a transfer list as long as a number goes
        const fs::path p = program("list", [](Writer& w) { w.Load(4, 0x1800000), w.Load(5, 0xFFFFFFFF), w.Call(119), w.Jump(w.Here()); });
        Game g(family, p, at / "wants");
        g.WaitForPictures(3);
        Check(g.Stop("a list without end") < 1.5, "a list without end doesn't hold Stop up");
    }
    // --- a disc: its program is found, reads a file from it and prints that ---
    {
        const fs::path elf = program("disc", [](Writer& w) {
            w.Put(Writer::ARGS, 1), w.Text(Writer::ARGS + 4, "cdrom0:\\DATA\\HELLO.TXT;1"), w.Files(0), w.Load(8, Writer::ANSWER), w.Add(Writer::Imm(0x23, 8, 20, 0));
            w.PutReg(Writer::ARGS, 20), w.Put(Writer::ARGS + 4, Writer::FILL), w.Put(Writer::ARGS + 8, 100), w.Put(Writer::ARGS + 12, 0), w.Files(2);
            w.Put(Writer::ARGS, 1), w.Put(Writer::ARGS + 4, Writer::FILL), w.Put(Writer::ARGS + 8, 20), w.Put(Writer::ARGS + 12, 0), w.Files(3), w.Call(4);
        });
        std::ifstream in(elf, std::ios::binary);
        const ps2_disc::Bytes code((std::istreambuf_iterator<char>(in)), {});
        const auto image = [&](const char* name, const ps2_disc::Bytes& data) {
            std::ofstream(at / name, std::ios::binary).write((const char*)data.data(), (std::streamsize)data.size());
            return at / name;
        };
        const std::vector<ps2_disc::File> files = {{"SYSTEM.CNF;1", ps2_disc::SystemCnf("SLES_123.45")}, {"SLES_123.45;1", code}, {"DATA/HELLO.TXT;1", ps2_disc::Text("hello from the disc\n")}};
        const ps2_disc::Bytes iso = ps2_disc::Iso(files);
        ps2_disc::Bytes whole; // the same with whole sectors, as a .bin; installed one may be called anything
        ps2_disc::Disc sectors(iso);
        for (uint64_t n = 0; n < iso.size() / 2048; n++)
        {
            uint8_t s[2352];
            sectors.read_raw(n, s);
            std::memset(s, 0, 24), std::memset(s + 1, 0xFF, 10), s[15] = 2;
            whole.insert(whole.end(), s, s + 2352);
        }
        for (const fs::path& p : {image("disc.iso", iso), image("disc.bin", whole)})
        {
            Game g(family, p, at / "disc");
            Check(g.WaitForEnd(20) && g.result == RA_OK && !g.Notices() && g.Said().find("program: hello from the disc") != std::string::npos && g.Said().find("number SLES-12345") != std::string::npos,
                  p.filename().string() + " plays: " + g.Said());
        }
        const auto refused = [&](const fs::path& p, const char* words) {
            Host h;
            h.host.struct_size = sizeof h.host, h.host.abi = RA_FAMILY_ABI, h.saves = at.string();
            h.host.log = [](const RaHost*, RaLogLevel, const char*, const char*) {};
            RaGameInfo info{};
            const std::string file = p.string();
            info.struct_size = sizeof info, info.game_id = "", info.console = "ps2", info.core = "", info.install_dir = "", info.disc_image = file.c_str(), info.game_code_lib = "";
            char why[500] = "";
            const bool no = !family->open(&h.host, &info, why, sizeof why) && std::strstr(why, words);
            Check(no, p.filename().string() + " is refused: " + why);
        };
        refused(image("other.iso", ps2_disc::Iso({{"A.TXT;1", ps2_disc::Text("a")}})), "not a PlayStation 2");
        refused(image("ps1.iso", ps2_disc::Iso({{"SYSTEM.CNF;1", ps2_disc::Text("BOOT = cdrom:\\A;1\r\n")}})), "not a PlayStation 2");
        refused(image("empty.iso", ps2_disc::Iso({files[0]})), "can't be read");
    }
    std::error_code ec;
    fs::remove_all(at, ec);
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
