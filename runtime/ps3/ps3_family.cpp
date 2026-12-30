// SPDX-License-Identifier: GPL-3.0-or-later
// The PlayStation 3 as a console family (../family/family.h): a library beside the program, which shows its
// pictures, plays its sound and gives it the player's pads and settings. A game is one readable program file (.elf),
// or a folder with one in it (USRDIR/EBOOT.BIN), and the library of its compiled code (tools/ps3/build_game.py).
//
// The console's disk is the folder ps3/dev_hdd0 among the player's saves; the place a homebrew program was started
// from (/app_home) is the folder ps3/app_home beside it. A program can write nowhere else: a game's own folder is only
// read, and what the game changes in it lies in dev_hdd0/game/<its ID>, in front of it (lv2::Options::behind).
//
// Threads: the console runs on one thread of its own (lv2.h), another one shows its pictures, so that a slow
// display never holds it up; the program's thread waits for the end.
#include "../family/family.h"
#include "../platform/utf8_path.h"
#include "loader/sfo.h"
#include "lv2/lv2.h"
#include "ps3_settings.h"
#ifdef PS3_CARD
#include "rsx/card/card.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;
using ps3::lv2::End;

struct RaGame
{
    const RaHost* host = nullptr;
    std::vector<uint8_t> program;
    ps3::lv2::Options options;
    std::mutex lock;
    std::condition_variable changed;
    bool running = false, paused = false, stopping = false, over = false; // under lock
    bool saved = false;                                                   // under lock: the program is over and its saves are settled
    // the newest picture that wasn't shown yet (blue, green, red, unused); under lock
    std::vector<uint32_t> picture;
    int width = 0, height = 0;
    bool fresh = false;
    std::set<uint32_t> missed; // where interpreting began although there is compiled code; only the console's thread uses it
    size_t missed_before = 0;  // of these, already in the list
    fs::path missed_list;      // empty: no compiled code, so nothing is missing from it
    std::string text; // what the program writes, up to the end of a line; only the console's thread uses it
};

namespace
{
RaGame* s_game = nullptr; // one per process

void Say(const RaHost* host, RaLogLevel level, const std::string& text) { host->log(host, level, "ps3", text.c_str()); }
void Say(RaLogLevel level, const std::string& text)
{
    if (s_game) Say(s_game->host, level, text);
    else std::fprintf(stderr, "%s\n", text.c_str());
}

// ---------------------------------------------------------------- the console's devices
bool ReadPad(int port, ps3::lv2::Pad& out)
{
    static const struct { uint16_t host, console; int pressure; } kButtons[] = {
        { 0x0001, 0x1000, 2 }, { 0x0002, 0x4000, 3 }, { 0x0004, 0x8000, 1 }, { 0x0008, 0x2000, 0 }, // up, down, left, right
        { 0x0010, 0x0800, -1 }, { 0x0020, 0x0100, -1 }, { 0x0040, 0x0200, -1 }, { 0x0080, 0x0400, -1 }, // start, select, L3, R3
        { 0x0100, 0x0004, 8 }, { 0x0200, 0x0008, 9 },                                               // L1, R1
        { 0x1000, 0x0040, 6 }, { 0x2000, 0x0020, 5 }, { 0x4000, 0x0080, 7 }, { 0x8000, 0x0010, 4 }, // cross, circle, square, triangle: by where they lie
    };
    constexpr int kTriggerDown = 30;
    if (port > 3) return false;
    RaPad pad{};
    pad.struct_size = sizeof pad;
    const RaHost* const host = s_game->host;
    if (host->pad(host, uint32_t(port), &pad) != RA_OK || !pad.connected) return false;
    out = {};
    for (const auto& b : kButtons)
        if (pad.buttons & b.host)
        {
            out.buttons |= b.console;
            if (b.pressure >= 0) out.pressure[b.pressure] = 255;
        }
    if (pad.lt > kTriggerDown) out.buttons |= 0x0001, out.pressure[10] = pad.lt;
    if (pad.rt > kTriggerDown) out.buttons |= 0x0002, out.pressure[11] = pad.rt;
    const auto right = [](int v) { return uint8_t((v + 32768) >> 8); };
    const auto down = [](int v) { return uint8_t(std::min((32768 - v) >> 8, 255)); }; // (the host's sticks: up is positive)
    out.left_x = right(pad.lx), out.left_y = down(pad.ly);
    out.right_x = right(pad.rx), out.right_y = down(pad.ry);
    return true;
}
void Rumble(int port, bool small, uint8_t large)
{
    if (port <= 3) s_game->host->rumble(s_game->host, uint32_t(port), uint16_t(large * 257), small ? 0xFFFF : 0);
}
void Sound(const float* left_right, int frames)
{
    RaAudioBlock b{};
    b.struct_size = sizeof b;
    b.format = RA_SAMPLES_F32;
    b.samples = left_right;
    b.frames = uint32_t(frames);
    b.channels = 2;
    b.rate = 48000;
    s_game->host->audio_push(s_game->host, &b);
}
void Picture(const uint8_t* pixels, int width, int height, int pitch)
{
    RaGame& g = *s_game;
    {
        std::lock_guard lock(g.lock);
        g.picture.resize(size_t(width) * size_t(height));
        for (int y = 0; y < height; y++)
        {
            const uint8_t* const line = pixels + size_t(y) * size_t(pitch);
            uint32_t* const to = g.picture.data() + size_t(y) * size_t(width);
            for (int x = 0; x < width; x++) // unused, red, green, blue -> the other way round
            {
                uint32_t v;
                std::memcpy(&v, line + 4 * size_t(x), 4);
                to[x] = ps3::Swap(v) | 0xFF000000;
            }
        }
        g.width = width, g.height = height;
        g.fresh = true;
    }
    g.changed.notify_all();
}
void Print(int, const char* text, size_t size)
{
    std::string& line = s_game->text;
    for (size_t k = 0; k < size; k++)
        if (text[k] == '\n' || line.size() > 2000)
        {
            Say(RA_LOG_INFO, "[program] " + line);
            line.clear();
            if (text[k] != '\n') line += text[k];
        }
        else if (text[k] != '\r') line += text[k];
}

// The hub offers to build a game again when this list has grown, and the build starts at these places too (tools/library_cores/core_ps3.py)
void ReadMissed(RaGame& game)
{
    std::ifstream f(game.missed_list);
    for (std::string line; std::getline(f, line);)
        if (const uint32_t at = uint32_t(std::strtoul(line.c_str(), nullptr, 16))) game.missed.insert(at);
    game.missed_before = game.missed.size();
}
void WriteMissed(const RaGame& game)
{
    if (game.missed_list.empty() || game.missed.size() == game.missed_before) return;
    std::string text;
    for (const uint32_t at : game.missed)
    {
        char line[16];
        std::snprintf(line, sizeof line, "%08X\n", unsigned(at));
        text += line;
    }
    // (a new file first: a list cut short would lose what is known)
    fs::path fresh = game.missed_list;
    fresh += ".new";
    std::ofstream f(fresh, std::ios::binary);
    f << text;
    f.close();
    std::error_code e;
    if (f) fs::rename(fresh, game.missed_list, e);
    if (!f || e)
    {
        std::error_code unimportant;
        fs::remove(fresh, unimportant);
        return Say(RA_LOG_WARN, "the list of code that wasn't compiled couldn't be written to " + PathShown(game.missed_list));
    }
    Say(RA_LOG_INFO, std::to_string(game.missed.size() - game.missed_before) + " places ran that weren't compiled: the next build has them");
}

void ShowPictures(RaGame* game)
{
    std::vector<uint32_t> picture;
    std::unique_lock lock(game->lock);
    for (;;)
    {
        game->changed.wait(lock, [&] { return game->fresh || game->over; });
        if (!game->fresh) return;
        game->fresh = false;
        picture.swap(game->picture);
        RaFrame f{};
        f.struct_size = sizeof f;
        f.kind = RA_FRAME_CPU_BGRA8;
        f.width = uint32_t(game->width), f.height = uint32_t(game->height);
        f.aspect = 16.0f / 9.0f;
        lock.unlock();
        f.pixels = picture.data();
        f.pitch = f.width * 4;
        f.done_us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        game->host->present(game->host, &f);
        lock.lock();
    }
}

void Play(RaGame* game)
{
    // (the card first: its driver can take seconds to start on a full computer, and until the program runs Stop has nothing to wait for)
#ifdef PS3_CARD
    const char* const how = game->host->setting(game->host, "ps3.graphics");
    if (!how || std::strcmp(how, "processor") != 0)
    {
        std::string what;
        if (ps3::rsx::card::Start(what))
        {
            Say(RA_LOG_INFO, "drawing with the graphics card: " + what);
            ps3::rsx::g_keep = ps3::rsx::card::Keep(), ps3::rsx::g_card = ps3::rsx::card::Draw;
            ps3::rsx::card::g_lost = [] {
                Say(RA_LOG_ERROR, "the graphics card stopped answering: the processor draws from now on");
                s_game->host->notice(s_game->host, RA_NOTICE_WARNING, "The graphics card stopped answering",
                                     "The game goes on, but the PC's processor draws it, which is slow. Save, and start the game again.");
            };
        }
        else Say(RA_LOG_WARN, "drawing with the processor, which is slow: " + what);
    }
#endif
    bool runs;
    {
        std::lock_guard lock(game->lock);
        runs = game->running = !game->stopping; // (told to stop before it began: it doesn't)
    }
    if (runs)
    {
        ps3::g_ppu_missed = game->missed_list.empty() ? nullptr : [](uint32_t at) { s_game->missed.insert(at); };
        const ps3::lv2::Outcome r = ps3::lv2::RunProgram(game->program, game->options);
        ps3::g_ppu_missed = nullptr;
        {
            std::lock_guard lock(game->lock);
            game->saved = true;
        }
        game->changed.notify_all();
        if (!game->text.empty()) Print(0, "\n", 1);
        for (int port = 0; port < 4; port++) Rumble(port, false, 0);
        if (r.end == End::Exited) Say(RA_LOG_INFO, r.stopped ? "the program was ended: it did not leave by itself" : "the program ended itself (" + std::to_string(r.code) + ")");
        else
        {
            Say(RA_LOG_ERROR, r.message);
            game->host->notice(game->host, RA_NOTICE_WARNING, "The game stopped", r.message.c_str());
        }
        for (const std::string& m : r.missing) Say(RA_LOG_WARN, "it asked for something that isn't there yet: " + m);
        Say(RA_LOG_INFO, "instructions interpreted: " + std::to_string(ps3::g_ppu_interpreted.load()));
        WriteMissed(*game);
    }
    // (the card last: on a full computer its driver can take seconds, and Stop waits only for the saves)
#ifdef PS3_CHECKS
    if (const char* slow = std::getenv("RECOMP_TEST_SLOW_GRAPHICS")) std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(slow)));
#endif
#ifdef PS3_CARD
    ps3::rsx::g_keep = nullptr, ps3::rsx::g_card = nullptr;
    ps3::rsx::card::Stop();
#endif
    {
        std::lock_guard lock(game->lock);
        game->over = true;
    }
    game->changed.notify_all();
}

// ---------------------------------------------------------------- the table's functions
// A game that is a folder, as the hub installs it (install/locked_games.cpp) and as a disc or the console's disk has it: the program is
// <folder>/USRDIR/EBOOT.BIN, beside USRDIR lies PARAM.SFO. false: a program on its own
bool SameWord(const fs::path& name, const char* word)
{
    std::string text = PathToUtf8(name);
    for (char& ch : text)
        if (ch >= 'a' && ch <= 'z') ch = char(ch - 32);
    return text == word;
}
bool SetGameFolder(const fs::path& program, const fs::path& own, ps3::lv2::Options& o)
{
    const fs::path usrdir = program.parent_path(), folder = usrdir.parent_path();
    if (!SameWord(program.filename(), "EBOOT.BIN") || !SameWord(usrdir.filename(), "USRDIR")) return false;
    std::ifstream f(folder / "PARAM.SFO", std::ios::binary);
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), {});
    ps3::Sfo sfo;
    std::string why;
    if (!ps3::Sfo_Read(bytes.data(), bytes.size(), sfo, &why)) return Say(RA_LOG_WARN, "it plays as a program on its own, its PARAM.SFO can't be read: " + why), false;
    o.behind.emplace_back("/app_home", usrdir);
    if (SameWord(folder.filename(), "PS3_GAME"))
    {
        o.game_type = 1;
        o.folders.emplace_back("/dev_bdvd", folder.parent_path());
        o.discs = { "/dev_bdvd" };
        o.arguments = { "/dev_bdvd/PS3_GAME/USRDIR/EBOOT.BIN" };
        return true;
    }
    // the folder's name on the console's disk is the game's ID: many homebrew programs have it written into them
    std::string id = sfo.Text("TITLE_ID");
    if (id.empty() || id.size() > 31 || !std::all_of(id.begin(), id.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_'; })) id = "GAME00001";
    std::error_code e;
    fs::create_directories(own / "dev_hdd0" / "game" / id / "USRDIR", e);
    o.game_type = 2;
    o.game_folder = id;
    o.behind.emplace_back("/dev_hdd0/game/" + id, folder);
    o.arguments = { "/dev_hdd0/game/" + id + "/USRDIR/EBOOT.BIN" };
    return true;
}

int Probe(const RaHost*, const RaGameInfo* info) { return info->console && !std::strcmp(info->console, "ps3"); }

RaGame* Open(const RaHost* host, const RaGameInfo* info, char* error, size_t error_size)
{
    const auto fail = [&](const std::string& why) -> RaGame* {
        if (error && error_size) std::snprintf(error, error_size, "%s", why.c_str());
        return nullptr;
    };
    if (s_game) return fail("a PlayStation 3 game is open already");
    if (!info->disc_image || !*info->disc_image) return fail("no program file was given");
    auto game = std::make_unique<RaGame>();
    game->host = host;
    const fs::path file = PathFromUtf8(info->disc_image);
    {
        std::ifstream f(file, std::ios::binary);
        if (!f) return fail("the program file can't be read: " + PathShown(file));
        game->program.assign(std::istreambuf_iterator<char>(f), {});
    }
    ps3::ProgramFile checked;
    if (const ps3::ReadResult r = ps3::ReadProgram(game->program.data(), game->program.size(), checked); !r) return fail(r.message);

    const char* const how = host->setting(host, "ps3.code");
    if (!how || std::strcmp(how, "interpreted") != 0)
    {
        const std::string code = info->game_code_lib ? info->game_code_lib : "";
        std::string why;
        if (code.empty()) why = "The game's code hasn't been built. Build the game.";
        else ps3::lv2::LoadCode(PathFromUtf8(code), game->program, why);
        if (!why.empty())
        {
            // (it plays all the same, only slowly)
            Say(host, RA_LOG_WARN, why + " It is interpreted.");
            host->notice(host, RA_NOTICE_WARNING, "The game runs slowly", why.c_str());
        }
        else if (char folder[4096]; host->path(host, RA_PATH_GAME, folder, sizeof folder) == RA_OK)
        {
            game->missed_list = PathFromUtf8(folder) / "missed_code.txt";
            ReadMissed(*game);
        }
    }

    char saves[4096];
    if (host->path(host, RA_PATH_SAVES, saves, sizeof saves) != RA_OK) return fail("there is no folder for its saves");
    ps3::lv2::Options& o = game->options;
    const fs::path own = PathFromUtf8(saves) / "ps3";
    std::error_code e;
    for (const char* const name : { "dev_hdd0", "app_home" })
    {
        fs::create_directories(own / name, e);
        if (e) return fail("the folder for its saves can't be made: " + PathShown(own / name));
        o.folders.emplace_back(std::string("/") + name, own / name);
    }
    fs::create_directories(own / "dev_hdd0" / "game", e);
    // the console's second part of the disk: only what games can make again. Without it they go on as well
    if (char cache[4096]; host->path(host, RA_PATH_CACHE, cache, sizeof cache) == RA_OK)
    {
        const fs::path second = PathFromUtf8(cache) / "ps3_dev_hdd1";
        fs::create_directories(second, e);
        if (!e) o.folders.emplace_back("/dev_hdd1", second);
    }
    o.arguments = { "/app_home/program.self" };
    if (SetGameFolder(file, own, o)) Say(host, RA_LOG_INFO, "a game's folder: the program is " + o.arguments[0]);
    o.real_time = true;
    o.pad = ReadPad;
    o.rumble = Rumble;
    o.sound = Sound;
    o.picture = Picture;
    o.print = Print;
    o.log = [](const std::string& text) { Say(RA_LOG_WARN, text); };
    o.notice = [](const std::string& title, const std::string& text) { s_game->host->notice(s_game->host, RA_NOTICE_WARNING, title.c_str(), text.c_str()); };
    o.unsaved = [](const fs::path& file, const std::string& why) {
        const std::string what = PathShown(file.filename()) + ": " + why;
        Say(RA_LOG_ERROR, "the last save couldn't be put in its place, " + PathShown(file) + ": " + why);
        s_game->host->notice(s_game->host, RA_NOTICE_WARNING, "The last save couldn't be put in its place", what.c_str());
    };
    s_game = game.get();
    return game.release();
}

int Start(RaGame* game)
{
    std::thread play(Play, game), show(ShowPictures, game);
    std::unique_lock lock(game->lock);
#ifdef _WIN32
    while (!game->over) // this thread is the window's: its messages go on
    {
        lock.unlock();
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
        for (MSG message; PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE);)
        {
            if (message.message == WM_QUIT) ps3::lv2::StopProgram();
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        lock.lock();
    }
#else
    game->changed.wait(lock, [&] { return game->over; });
#endif
    lock.unlock();
    play.join();
    show.join();
    return RA_OK;
}
int Pause(RaGame* game, int paused)
{
    std::lock_guard lock(game->lock);
    game->paused = paused != 0;
    if (!game->stopping) ps3::lv2::HoldProgram(game->paused);
    return RA_OK;
}
RaRunState State(RaGame* game)
{
    std::lock_guard lock(game->lock);
    if (game->over || game->stopping) return RA_STATE_STOPPING;
    if (!game->running) return RA_STATE_STARTING;
    return game->paused ? RA_STATE_PAUSED : RA_STATE_RUNNING;
}
// The program is asked to leave, as the console's menu does it, so that it can save. Many never listen: if nobody has
// taken the message after kNobody, or the program is still there after kPatience, it is ended. The host waits 5 seconds.
// Once its saves are settled the answer is yes: what is left (the graphics card is put away) gets kLastThings and no more.
int Stop(RaGame* game)
{
    constexpr std::chrono::milliseconds kNobody{ 500 }, kPatience{ 2500 }, kLastThings{ 1000 }, kAll{ 4900 }; // (after StopProgram it may finish a file first; a busy PC needs all the time there is)
    const auto end = std::chrono::steady_clock::now() + kAll;
    std::unique_lock lock(game->lock);
    game->stopping = true;
    if (!game->running || game->over) return RA_OK;
    ps3::lv2::RequestExit();
    ps3::lv2::HoldProgram(false);
    const auto saved = [&] { return game->saved || game->over; };
    const auto lastThings = [&] {
        game->changed.wait_until(lock, std::min(end, std::chrono::steady_clock::now() + kLastThings), [&] { return game->over; });
        return RA_OK;
    };
    if (game->changed.wait_for(lock, kNobody, saved)) return lastThings();
    if (!ps3::lv2::ExitWaits() && game->changed.wait_for(lock, kPatience - kNobody, saved)) return lastThings();
    ps3::lv2::StopProgram();
    return game->changed.wait_until(lock, end, saved) ? lastThings() : RA_ERR_FAILED;
}
} // namespace

// what the shared code needs of a program (../platform/fiber.h)
[[noreturn]] void Fatal(const std::string& text)
{
    Say(RA_LOG_ERROR, text);
    std::abort(); // (the host's crash handler writes the report)
}

extern "C" RA_FAMILY_EXPORT const RaFamily* ra_family_get(uint32_t abi)
{
    static const RaFamily family = [] {
        RaFamily f{};
        f.struct_size = sizeof f;
        f.abi = RA_FAMILY_ABI;
        f.id = "ps3";
        f.name = "PlayStation 3";
        f.settings = kPs3Settings;
        f.setting_count = uint32_t(std::size(kPs3Settings));
        f.probe = Probe;
        f.open = Open;
        f.start = Start;
        f.pause = Pause;
        f.state = State;
        f.stop = Stop;
        return f;
    }();
    return abi == RA_FAMILY_ABI ? &family : nullptr;
}
