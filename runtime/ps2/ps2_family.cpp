// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch.
//
// The PlayStation 2 as a console family (runtime/family/family.h): a library beside the program, which gives the host finished pictures
// and sound and takes pads and settings from it. It plays program files (.elf), whose own files are read from the folder they lie in, and discs
// (.iso, .cue, .chd ...), whose SYSTEM.CNF names the program.
// The way it runs, pauses and stops follows our Saturn family (runtime/saturn/family.cpp).
#include "disc/disc_files.h"
#include "family/family.h"
#include "ps2/ps2_game.h"
#include "ps2/vu_built.h"
#include "ps2/system.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

struct RaGame
{
    const RaHost* host = nullptr;
    std::vector<uint8_t> file; // the program's file: `program` only points into it
    ps2::Program program;
    fs::path folder, card; // the program's own files; the memory card's file
    std::shared_ptr<DiscSource> disc; // instead of the folder
    std::string name;                 // what the program is called on it: "cdrom0:\\MAIN.ELF;1"
    char region = 'A';                // by its number: A America, E Europe, J Japan
    const Ps2Library* code = nullptr;
    std::vector<const vu::Piece*> vu_pieces; // the vector units' programs of that library
    vu::Library vu_programs{};
    std::atomic<bool> stop{false}, paused{false}, reset{false};
    std::atomic<int> state{RA_STATE_STARTING};
    std::mutex lock;
    std::condition_variable changed; // paused, stop, ended
    bool ended = false;
    int result = RA_OK;
    // For the graphics chip's own thread, which may look at nothing else in here (Cut): since when the program is to end (the clock's count; 0: nobody
    // has asked), whether the memory card was quiet when the console last looked, and that it is over, whoever of the two said so.
    std::atomic<int64_t> asked{0};
    std::atomic<bool> quiet{false}, over{false};
    // On the console's thread only: the console, that it knows it is to end (`leaving`), and that it has just stood still.
    ps2::System* console = nullptr;
    bool leaving = false, stood = false;
    size_t missing = 0; // how much of what isn't there has been said
    bool told_foreign = false;
    fs::path found_file, missed_file; // code that isn't in the program's file, for the next build
    ps2::FoundCode found;
    std::string line, told; // what the program prints, until a line is full; the last trouble with the card
    double run_s = 0, show_s = 0; // time spent on running the console and on its pictures, for the log
    uint64_t fields = 0;
};

namespace
{
using Clock = std::chrono::steady_clock;

fs::path Utf8(const char* text) { return fs::path(reinterpret_cast<const char8_t*>(text)); }
void Say(RaGame* g, RaLogLevel level, const std::string& text) { g->host->log(g->host, level, "ps2", text.c_str()); }
void Tell(RaGame* g, const char* title, const std::string& text)
{
    Say(g, RA_LOG_WARN, text);
    if (g->host->notice)
        g->host->notice(g->host, RA_NOTICE_WARNING, title, text.c_str());
}

// The host's pad (an Xbox 360 controller's layout) as a DualShock 2.
iop::Pad PadOf(const RaHost* host, int port)
{
    RaPad p{};
    p.struct_size = sizeof p;
    iop::Pad out;
    out.there = host->pad(host, (uint32_t)port, &p) == RA_OK && p.connected;
    if (!out.there)
        return out;
    static const struct { uint16_t host, console; } MAP[] = {
        {0x0001, iop::B_UP}, {0x0002, iop::B_DOWN}, {0x0004, iop::B_LEFT}, {0x0008, iop::B_RIGHT}, {0x0010, iop::B_START}, {0x0020, iop::B_SELECT},
        {0x0040, iop::B_L3}, {0x0080, iop::B_R3}, {0x0100, iop::B_L1}, {0x0200, iop::B_R1}, {0x1000, iop::B_CROSS}, {0x2000, iop::B_CIRCLE},
        {0x4000, iop::B_SQUARE}, {0x8000, iop::B_TRIANGLE}};
    for (const auto& m : MAP)
        if (p.buttons & m.host)
            out.buttons |= m.console;
    // The two lower shoulder buttons are the only ones whose pressure this pad knows; a light touch doesn't press them yet.
    constexpr uint8_t TOUCH = 24;
    if (p.lt > TOUCH)
        out.buttons |= iop::B_L2, out.pressure[10] = p.lt;
    if (p.rt > TOUCH)
        out.buttons |= iop::B_R2, out.pressure[11] = p.rt;
    const auto stick = [](int v) { return (uint8_t)std::clamp((v + 32768) >> 8, 0, 255); };
    out.sticks[0] = stick(p.rx), out.sticks[1] = stick(-1 - p.ry), out.sticks[2] = stick(p.lx), out.sticks[3] = stick(-1 - p.ly);
    return out;
}

// The program's translated code (tools/library_cores/core_ps2.py), or nullptr with the reason. It stays loaded to the end. Whether it fits the
// program needs no check: each function's bytes are compared with memory before it runs (runtime/mips/mips_code.h).
const Ps2Library* LoadCode(const char* file, std::string& why)
{
#ifdef _WIN32
    const HMODULE module = LoadLibraryW(Utf8(file).wstring().c_str());
    if (!module)
        return why = "Windows error " + std::to_string(GetLastError()), nullptr;
    const auto get = reinterpret_cast<Ps2GetLibrary>(reinterpret_cast<void*>(GetProcAddress(module, PS2_LIBRARY_EXPORT)));
#else
    void* const module = dlopen(file, RTLD_NOW | RTLD_LOCAL);
    if (!module)
    {
        const char* const text = dlerror();
        return why = text ? text : "?", nullptr;
    }
    const auto get = reinterpret_cast<Ps2GetLibrary>(dlsym(module, PS2_LIBRARY_EXPORT));
#endif
    if (!get)
        return why = "it holds no PlayStation 2 code", nullptr;
    const Ps2Library* const library = get(PS2_LIBRARY_ABI);
    if (!library || library->abi != PS2_LIBRARY_ABI || library->state_size != sizeof(ee::State) || library->vu_state_size != sizeof(vu::Machine))
        return why = "it was built for another version of RecompArch", nullptr;
    return library;
}

bool Leaving(const RaGame* g) { return g->stop || g->reset; }
constexpr std::chrono::milliseconds FOR_SAVING{2000}; // how long a program that is just saving may go on: the host waits five seconds for Stop
void AskToEnd(RaGame* g) // the first one counts; then come `stop` or `reset`
{
    int64_t nobody = 0;
    g->asked.compare_exchange_strong(nobody, Clock::now().time_since_epoch().count());
}
Clock::duration Since(const RaGame* g) // since it was asked to end
{
    const int64_t at = g->asked;
    return at ? Clock::now().time_since_epoch() - Clock::duration(at) : Clock::duration(0);
}
void StandStill(RaGame* g) // until the player goes on, or ends it
{
    // (What the memory card hasn't written yet waits as well: a program that is ended while it is paused loses nothing it had saved.)
    for (uint32_t port = 0; port < 2; port++)
        g->host->rumble(g->host, port, 0, 0);
    std::unique_lock<std::mutex> l(g->lock);
    g->state = RA_STATE_PAUSED;
    g->changed.notify_all();
    g->changed.wait(l, [&] { return !g->paused || g->stop; });
    g->state = RA_STATE_RUNNING;
    g->stood = true;
}
// The console asks this all the time, wherever the program is (System::Ask), and always on its own thread. True: end it here. A program that is just
// saving may go on until the memory card is quiet, but not longer than FOR_SAVING.
bool End(const void* user)
{
    RaGame* const g = static_cast<RaGame*>(const_cast<void*>(user));
    if (g->paused && !g->stop)
        StandStill(g);
    ps2::MemoryCard& card = g->console->io.card[0];
    const bool quiet = card.Quiet();
    if (g->quiet != quiet)
        g->quiet = quiet;
    if (!Leaving(g))
        return false;
    if (!g->leaving)
        AskToEnd(g), g->leaving = true, card.ending = true; // (Reset sets no time: the program may be standing still)
    if (quiet || Since(g) > FOR_SAVING)
        g->over = true;
    return g->over;
}
// The graphics chip asks this for every shape, mostly on a thread of its own, while the console may be at anything, also waiting for the chip. So it
// only looks at what is atomic, and a pause is none of its business: it draws what it has, and the console stands still by itself. While a
// save is being finished it goes on drawing too, because what is saved may be a picture of the game. Once nothing more is drawn the program may
// not go on either (`over`): it could save what isn't there.
bool Cut(const void* user)
{
    RaGame* const g = static_cast<RaGame*>(const_cast<void*>(user));
    if (g->over)
        return true;
    if (!Leaving(g) || !(g->quiet || Since(g) > FOR_SAVING))
        return false;
    return g->over = true;
}

std::unique_ptr<ps2::System> Begin(RaGame* g)
{
    auto console = std::make_unique<ps2::System>();
    ps2::System& c = *console;
    c.collect = false;
    c.Threads(std::clamp((int)std::thread::hardware_concurrency() - 2, 0, 7)); // (the program itself and the hub want one each)
    c.found = g->found_file.empty() ? nullptr : &g->found;
    c.io.folder = g->folder, c.io.disc = g->disc, c.io.region = g->region, c.name = g->name, g->missing = 0;
    c.io.clock = [] { // the console's clock runs on Japan's time, nine hours before UTC
        using namespace std::chrono;
        const auto now = floor<seconds>(system_clock::now()) + hours(9);
        const year_month_day day(floor<days>(now));
        const hh_mm_ss time(now - floor<days>(now));
        return std::array<uint8_t, 6>{(uint8_t)((int)day.year() % 100), (uint8_t)(unsigned)day.month(), (uint8_t)(unsigned)day.day(),
                                      (uint8_t)time.hours().count(), (uint8_t)time.minutes().count(), (uint8_t)time.seconds().count()};
    };
    c.io.pad = [g](int port) { return PadOf(g->host, port); };
    c.io.rumble = [g](int port, bool small, uint8_t big) { if (!Leaving(g)) g->host->rumble(g->host, (uint32_t)port, (uint16_t)(big * 257), small ? 0xFFFF : 0); };
    c.io.sound = [g](const int16_t* pairs, int count) {
        if (Leaving(g))
            return;
        RaAudioBlock b{};
        b.struct_size = sizeof b;
        b.format = RA_SAMPLES_S16;
        b.samples = pairs;
        b.frames = (uint32_t)count;
        b.channels = 2;
        b.rate = 48000;
        g->host->audio_push(g->host, &b);
    };
    c.io.print = [g](std::string_view text) {
        for (const char ch : text)
            if (ch == '\n' || g->line.size() >= 400)
                Say(g, RA_LOG_INFO, "program: " + g->line), g->line.clear();
            else if (ch != '\r')
                g->line += ch;
    };
    std::string why;
    if (!c.io.card[0].Insert(g->card, why))
        Tell(g, "Saves", "The memory card's file (" + g->card.filename().string() + ") can't be used: " + why + ". It stays as it is; the program plays without a memory card.");
    if (!c.io.card[0].note.empty())
        Tell(g, "Saves", c.io.card[0].note);
    if (g->code && g->code->vu_count)
        c.UseVuPrograms(&g->vu_programs);
    if (!c.Load(g->program, g->code ? g->code->pieces : nullptr, g->code ? g->code->count : 0))
        Say(g, RA_LOG_ERROR, c.problem);
    g->console = console.get(), g->leaving = false, g->asked = 0, g->quiet = false, g->over = false; // (the chip has nothing to do yet)
    c.Ask(End, Cut, g);
    return console;
}

// What the television shows: output circuit 2 when it is on, as programs with one picture use it, else circuit 1. Black when both are off.
void Show(RaGame* g, const ps2::System& c)
{
    const gs::Machine& chip = c.Hardware().chip;
    gs::Picture p = gs::Shown(chip, (uint32_t)(chip.pmode >> 1 & 1));
    if (p.pixels.empty())
        p.width = 640, p.height = 448, p.pixels.assign((size_t)p.width * p.height, 0xFF000000);
    for (uint32_t& v : p.pixels) // red and blue change places
        v = (v & 0xFF00FF00) | (v & 0xFF) << 16 | (v >> 16 & 0xFF);
    RaFrame f{};
    f.struct_size = sizeof f;
    f.kind = RA_FRAME_CPU_BGRA8;
    f.width = p.width;
    f.height = p.height;
    f.aspect = 4.0f / 3.0f;
    f.pixels = p.pixels.data();
    f.pitch = p.width * 4;
    f.done_us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
    g->host->present(g->host, &f);
}
// A card's file that can't be written: the player hears it once, and again when the reason is another one.
void CardTrouble(RaGame* g, ps2::System& c)
{
    const std::string& now = c.io.card[0].problem;
    if (now == g->told)
        return;
    g->told = now;
    if (!now.empty())
        Tell(g, "Saves", c.io.card[0].kept ? "The memory card's file can't be replaced at the moment: " + now + ". The new card is kept beside it and takes its place as soon as that works."
                                           : "The memory card couldn't be written: " + now + ". What was saved last is not kept.");
}
// What the program asked for and isn't there, as soon as it asks. A disc whose own programs for the second processor can't start: the player hears why
// it stands still or stays silent. (A program file goes on without them, as most homebrew does.)
void SayMissing(RaGame* g, const ps2::System& c)
{
    for (; g->missing < c.io.missing.size(); g->missing++)
        Say(g, RA_LOG_WARN, "not there: " + c.io.missing[g->missing]);
    if (g->disc && !g->told_foreign && !c.io.foreign.empty())
        g->told_foreign = true, Tell(g, "PlayStation 2", "A program that this disc brings for the console's second processor (" + c.io.foreign +
                                     ") needs something RecompArch doesn't have yet. What needs it doesn't work: sound, or the whole game.");
}
// Takes the card out. `cut`: the program was ended in the middle, so what it hadn't finished saving is dropped.
void TakeCard(RaGame* g, ps2::System& c, bool cut)
{
    ps2::MemoryCard& card = c.io.card[0];
    // (all waiting together stays within FOR_SAVING)
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(FOR_SAVING - Since(g));
    const bool ok = card.Eject(cut, g->leaving ? (int)std::clamp<int64_t>(left.count(), 100, 1000) : 500);
    if (card.dropped)
        Tell(g, "Saves", "The program was ended while it was changing the memory card. The card is as it was before that.");
    if (!ok)
        CardTrouble(g, c);
}
void SayCompiled(RaGame* g, const ps2::System& c)
{
    const double n = (double)std::max<uint64_t>(1, g->fields);
    char text[240];
    std::snprintf(text, sizeof text, "instructions: %.4f %% compiled, of %llu; a half picture took %.1f ms to run and %.1f ms to show (16.7 ms are there)",
                  c.instructions ? 100.0 - 100.0 * (double)c.interpreted / (double)c.instructions : 0.0, (unsigned long long)c.instructions,
                  g->run_s * 1000 / n, g->show_s * 1000 / n);
    Say(g, RA_LOG_INFO, text);
    if (const int64_t built = c.VuPairs(true), stepped = c.VuPairs(false); built + stepped)
        std::snprintf(text, sizeof text, "vector units: %.2f %% compiled, of %llu pairs", 100.0 * (double)built / (double)(built + stepped), (unsigned long long)(built + stepped)),
            Say(g, RA_LOG_INFO, text);
}

// Code the build couldn't see (found_code.h): kept beside the game, and the hub offers to build it again.
void KeepFound(RaGame* g)
{
    if (g->found_file.empty() || !g->found.Grown())
        return;
    fs::path fresh = g->missed_file;
    fresh += ".new";
    std::error_code ec;
    if (g->found.Write(g->found_file))
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        if (out << g->found.List(), !out.flush())
            ec = std::make_error_code(std::errc::io_error);
        out.close();
        if (!ec)
            fs::rename(fresh, g->missed_file, ec);
    }
    else
        ec = std::make_error_code(std::errc::io_error);
    if (ec)
        Say(g, RA_LOG_WARN, "the code that was found while playing couldn't be written down for the next build");
    else
        Say(g, RA_LOG_INFO, "code found while playing: " + std::to_string(g->found.Entries()) + " places, " + std::to_string(g->found.VuPrograms()) + " vector unit programs; it is translated too when the game is built again");
}

void Play(RaGame* g)
{
    std::unique_ptr<ps2::System> console = Begin(g);
    g->state = RA_STATE_RUNNING;
    constexpr double FIELD = (double)hw::FIELD_CYCLES / 294912000.0; // seconds a half picture takes
    Clock::time_point due = Clock::now();
    bool runs = console->problem.empty();
    while (runs)
    {
        const Clock::time_point begin = Clock::now();
        runs = console->RunPicture();
        const Clock::time_point ran = Clock::now();
        if (console->Stopped() && !g->stop) // a reset
        {
            TakeCard(g, *console, true);
            Say(g, RA_LOG_INFO, "started again");
            console.reset();
            g->reset = false;
            console = Begin(g);
            runs = console->problem.empty();
            due = Clock::now();
            continue;
        }
        CardTrouble(g, *console);
        SayMissing(g, *console);
        if (Leaving(g)) // (it only finishes saving: nobody looks or listens any more, and it needn't take its time)
            continue;
        Show(g, *console);
        if (!g->stood) // (a pause isn't work)
            g->run_s += std::chrono::duration<double>(ran - begin).count(), g->show_s += std::chrono::duration<double>(Clock::now() - ran).count(), g->fields++;
        // the console's own speed; after a long stop (the computer slept, say) it doesn't try to catch up
        due += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(FIELD));
        const Clock::time_point now = Clock::now();
        if (std::exchange(g->stood, false) || now > due + std::chrono::milliseconds(100))
            due = now;
        if (due > now + std::chrono::milliseconds(2))
            std::this_thread::sleep_until(due - std::chrono::milliseconds(2));
        while (Clock::now() < due)
            std::this_thread::yield();
    }
    for (uint32_t port = 0; port < 2; port++)
        g->host->rumble(g->host, port, 0, 0);
    if (!g->line.empty())
        Say(g, RA_LOG_INFO, "program: " + g->line);
    SayCompiled(g, *console);
    SayMissing(g, *console);
    if (!console->problem.empty())
    {
        g->result = RA_ERR_FAILED;
        Tell(g, "PlayStation 2", "The program stopped: it needs something RecompArch can't do yet (" + console->problem + ").");
    }
    else if (!console->Stopped())
        Say(g, RA_LOG_INFO, "the program has ended by itself");
    TakeCard(g, *console, console->Stopped() || !console->problem.empty());
    KeepFound(g);
}

// Whether a file is a disc's image. An installed program is called rom.bin, so what it begins with goes first.
bool IsDisc(const fs::path& file)
{
    char first[4]{};
    std::ifstream(file, std::ios::binary).read(first, 4);
    return std::memcmp(first, "\x7F" "ELF", 4) != 0 && (DiscImage_HasKnownName(file) || std::memcmp(first, "\0\xFF\xFF\xFF", 4) == 0);
}
// Puts the disc into the drive and finds its program. "": all is well.
std::string OpenDisc(RaGame* g, const fs::path& file)
{
    std::string error;
    g->disc = DiscImage_Open(file, &error);
    if (!g->disc)
        return error;
    DiscFile f;
    std::vector<uint8_t> text;
    if (!DiscFiles_Find(*g->disc, "SYSTEM.CNF", f) || !DiscFiles_Read(*g->disc, f, text, 4096))
        return "this is not a PlayStation 2 game's disc, or its image is damaged";
    const ps2::BootInfo boot = ps2::ReadSystemCnf(std::string_view((const char*)text.data(), text.size()));
    if (boot.kind != ps2::DiscKind::Ps2)
        return "this is not a PlayStation 2 game's disc";
    if (!DiscFiles_Find(*g->disc, boot.path, f) || !DiscFiles_Read(*g->disc, f, g->file, 32u << 20))
        return "the disc's program (" + boot.path + ") can't be read: its image is damaged or cut off";
    g->name = "cdrom0:\\" + boot.path + ";1";
    std::replace(g->name.begin(), g->name.end(), '/', '\\');
    if (boot.game_id.size() > 2) // SLUS, SCUS: America; SLES, SCES: Europe; SLPS, SLPM, SCPS ...: Japan and Asia
        g->region = boot.game_id[2] == 'U' ? 'A' : boot.game_id[2] == 'E' ? 'E' : 'J';
    Say(g, RA_LOG_INFO, "disc: program " + boot.path + (boot.game_id.empty() ? "" : ", number " + boot.game_id) + (boot.version.empty() ? "" : ", version " + boot.version) +
                            (boot.video.empty() ? "" : ", " + boot.video));
    return "";
}

// ---- the table's functions ----

int Probe(const RaHost*, const RaGameInfo* game) { return game->console && !std::strcmp(game->console, "ps2") ? 1 : 0; }

RaGame* Open(const RaHost* host, const RaGameInfo* game, char* err, size_t err_size)
{
    const auto fail = [&](const std::string& why) -> RaGame* {
        if (err && err_size)
            std::snprintf(err, err_size, "%s", why.c_str());
        return nullptr;
    };
    fs::path file;
    std::error_code ec;
    if (game->disc_image && *game->disc_image)
        file = Utf8(game->disc_image);
    else if (game->install_dir && fs::is_regular_file(Utf8(game->install_dir) / "program.elf", ec))
        file = Utf8(game->install_dir) / "program.elf";
    if (file.empty())
        return fail("there is no disc or program file to play");
    const uintmax_t size = fs::file_size(file, ec);
    if (ec)
        return fail("the file could not be opened");
    auto g = std::make_unique<RaGame>();
    g->host = host;
    if (IsDisc(file))
    {
        if (const std::string why = OpenDisc(g.get(), file); !why.empty())
            return fail(why);
    }
    else
    {
        if (size > 64u << 20)
            return fail("the file is too big for a PlayStation 2 program");
        g->file.resize((size_t)size);
        std::ifstream in(file, std::ios::binary);
        if (!in.read(reinterpret_cast<char*>(g->file.data()), (std::streamsize)size))
            return fail("the file could not be read");
        g->folder = file.parent_path();
    }
    std::string error;
    if (!ps2::ReadProgram(g->file, g->program, error))
        return fail(error);
    char saves[4096];
    if (host->path(host, RA_PATH_SAVES, saves, sizeof saves) != RA_OK)
        return fail("there is no folder for saves");
    g->card = Utf8(saves) / "memory_card_1.ps2";
    if (game->game_code_lib && *game->game_code_lib)
    {
        std::string why;
        g->code = LoadCode(game->game_code_lib, why);
        if (!g->code)
            Say(g.get(), RA_LOG_WARN, "the program's compiled code can't be used (" + why + "). Build it again; until then it runs interpreted, which is much slower");
        // (only with compiled code: without, everything would count as missing)
        char folder[4096];
        if (g->code)
            g->vu_programs = ps2::System::Together({g->code->vu_programs, g->code->vu_count}, g->vu_pieces);
        if (g->code && host->path(host, RA_PATH_GAME, folder, sizeof folder) == RA_OK)
        {
            g->missed_file = Utf8(folder) / "missed_code.txt", g->found_file = Utf8(folder) / "found_code.bin";
            g->found.Read(g->found_file);
        }
    }
    return g.release();
}

// Runs the game to its end. The console has a thread of its own, so that a slow window never slows it.
int Start(RaGame* g)
{
    std::thread console([g] {
        try { Play(g); }
        catch (const std::exception& e)
        {
            g->result = RA_ERR_FAILED;
            Say(g, RA_LOG_ERROR, e.what());
        }
        std::lock_guard<std::mutex> l(g->lock);
        g->state = RA_STATE_STOPPING;
        g->ended = true;
        g->changed.notify_all();
    });
    for (std::unique_lock<std::mutex> l(g->lock); !g->ended;)
    {
#ifdef _WIN32
        l.unlock(); // the host's window lives on this thread
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);)
        {
            if (m.message == WM_QUIT)
                g->stop = true;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        l.lock();
#else
        g->changed.wait(l);
#endif
    }
    console.join();
    return g->result;
}

int Pause(RaGame* g, int paused)
{
    std::unique_lock<std::mutex> l(g->lock);
    g->paused = paused != 0;
    g->changed.notify_all();
    if (paused)
        g->changed.wait_for(l, std::chrono::seconds(1), [&] { return g->state == RA_STATE_PAUSED || g->ended; });
    return RA_OK;
}
RaRunState State(RaGame* g) { return RaRunState(g->state.load()); }
int Reset(RaGame* g) { return g->reset = true, RA_OK; }
// Returns once the memory card is written.
int Stop(RaGame* g)
{
    std::unique_lock<std::mutex> l(g->lock);
    AskToEnd(g);
    g->stop = true;
    g->changed.notify_all();
    if (g->state == RA_STATE_STARTING)
        return RA_OK;
    return g->changed.wait_for(l, std::chrono::seconds(5), [&] { return g->ended; }) ? RA_OK : RA_ERR_FAILED;
}
} // namespace

extern "C" RA_FAMILY_EXPORT const RaFamily* ra_family_get(uint32_t host_abi)
{
    static const RaFamily family = [] {
        RaFamily f{};
        f.struct_size = sizeof f;
        f.abi = RA_FAMILY_ABI;
        f.id = "ps2";
        f.name = "PlayStation 2";
        f.probe = Probe;
        f.open = Open;
        f.start = Start;
        f.pause = Pause;
        f.state = State;
        f.reset = Reset;
        f.stop = Stop;
        return f;
    }();
    return host_abi == RA_FAMILY_ABI ? &family : nullptr;
}
