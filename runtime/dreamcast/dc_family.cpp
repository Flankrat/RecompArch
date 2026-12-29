// SPDX-License-Identifier: GPL-3.0-or-later
// dc_family.cpp: the Dreamcast as a console family (runtime/family/family.h): a library beside the program, which gives
// the host finished pictures and takes pads and settings from it. It plays discs (dc_disc.h) and program files (dc_file.h) on
// dc_machine.h, started by our own system calls; no file from a console is needed.
//
// Sound: what the sound chip's voices and the disc's music give (dc_voice.cpp), at the chip's own 44,100 samples a second. No
// effects program yet.
//
// Saves: each controller has a memory unit in it. Its contents are vmu_a1.bin to vmu_d1.bin in the game's saves folder
// (dc_saves.h keeps them whole), the console's settings memory is settings.bin.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <string>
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
#pragma comment(lib, "user32.lib")                  // (the window's messages)
#endif

#include "dreamcast/dc_calls.h"
#include "dreamcast/dc_code.h"
#include "dreamcast/dc_file.h"
#include "dreamcast/dc_image.h"
#include "dreamcast/dc_saves.h"
#include "dreamcast/dc_settings.h"
#include "family/family.h"
#include "platform/save_gate.h"

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

struct RaGame
{
    const RaHost* host = nullptr;
    std::vector<uint8_t> program, boot;             // boot: a disc's first 16 sectors, which a console leaves in memory
    std::unique_ptr<DcImage> disc;                  // none: a program file
    fs::path missed_file;                           // what had to be interpreted, for the next build
    bool compiled = false;

    std::unique_ptr<DcMachine> machine;
    std::unique_ptr<DcCalls> calls;
    std::unique_ptr<DcSaveFile> unit[4], settings;
    bool settings_changed = false;

    std::vector<uint32_t> picture;                  // the last finished one, until it is shown
    int width = 0, height = 0;
    bool fresh = false;
    int left = -1;                                  // DC_LEAVE_..., once the program has given up the console
    std::string said;                               // the program's own line on the serial port, not finished yet
    unsigned lines = 0, told = 0;                   // of the log: what the program said, and what the console said of it (kLinesLogged)
    uint64_t samples = 0;                           // of the console's sound that went to the host

    bool fast = false;                              // tests: as fast as it goes
    std::atomic<bool> stop{false}, paused{false}, reset{false};
    std::atomic<int> state{RA_STATE_STARTING};
    std::mutex lock;
    std::condition_variable changed;                // paused, stop, ended
    bool ended = false;
};

namespace
{
constexpr uint32_t kBootAt = 0x8C008000;            // where a console loads a disc's first 16 sectors to (bios/start.cpp)
constexpr unsigned kLinesLogged = 2000;             // of each kind; a program that talks or starts again for ever mustn't fill the disk
constexpr uint64_t kSaveTime = 2 * DC_CLOCK;         // how long a stop, pause or reset waits for a save that isn't through
constexpr uint64_t kStep = DC_CLOCK / 1000, kLongest = DC_CLOCK / 50;   // looked for a new picture this often; without one: 50 rounds a second

constexpr const char* kLocked = "This game's saves can't be read now, perhaps because another program has them open. Close it and try again: ";

fs::path Utf8(const char* text) { return fs::path(reinterpret_cast<const char8_t*>(text)); }
void Say(const RaGame* g, RaLogLevel level, const std::string& text) { g->host->log(g->host, level, "dc", text.c_str()); }
// What the console says of the program as often as the program makes it (it starts again, a watchdog, ...)
void SayOften(RaGame* g, const std::string& text)
{
    if (g->told < kLinesLogged) Say(g, RA_LOG_INFO, text);
    else if (g->told == kLinesLogged) Say(g, RA_LOG_INFO, "(it goes on; no more of it is logged)");
    g->told++;
}
void Tell(const RaGame* g, const char* title, const std::string& text)
{
    if (g->host->notice) g->host->notice(g->host, RA_NOTICE_WARNING, title, text.c_str());
}

// The console's clock at its start: seconds since 1950, by the wall clock here
uint32_t DateNow()
{
    const std::time_t now = std::time(nullptr);
    std::tm local{}, utc{};
#ifdef _WIN32
    localtime_s(&local, &now), gmtime_s(&utc, &now);
#else
    localtime_r(&now, &local), gmtime_r(&now, &utc);
#endif
    utc.tm_isdst = local.tm_isdst;                  // (so that the difference is the whole distance to UTC)
    constexpr int64_t kFrom1950 = (20 * 365 + 5) * 86400;
    return uint32_t(int64_t(now) + int64_t(std::difftime(std::mktime(&local), std::mktime(&utc))) + kFrom1950);
}

// The host's pad (an Xbox 360 controller's layout) as the console's: the letters are the same ones
void ReadPads(RaGame* g)
{
    static const struct { uint16_t host, console; } kMap[] = {
        {0x0001, 0x10}, {0x0002, 0x20}, {0x0004, 0x40}, {0x0008, 0x80}, {0x0010, 0x08},                 // cross, Start
        {0x1000, 0x04}, {0x2000, 0x02}, {0x4000, 0x400}, {0x8000, 0x200},                               // A B X Y
    };
    const auto stick = [](int v) { return uint8_t(std::clamp((v + 32768) >> 8, 0, 255)); };
    for (uint32_t port = 0; port < 4; port++)
    {
        RaPad in{};
        in.struct_size = sizeof in;
        DcPad out;
        if (g->host->pad(g->host, port, &in) == RA_OK && in.connected)
        {
            out.connected = true;
            for (const auto& m : kMap)
                if (in.buttons & m.host) out.buttons |= m.console;
            for (const uint16_t both : {uint16_t(0x30), uint16_t(0xC0)})
                if ((out.buttons & both) == both) out.buttons &= uint16_t(~both);       // (no real cross does it)
            // (a shoulder button is a trigger pulled all the way: this console has only the two triggers)
            out.left = in.buttons & 0x0100 ? 255 : in.lt, out.right = in.buttons & 0x0200 ? 255 : in.rt;
            out.x = stick(in.lx), out.y = stick(-int(in.ly));                          // (up is 0 here)
        }
        g->machine->pad[port] = out;
        g->machine->vmu[port].connected = out.connected;
    }
}

using Bytes = std::vector<uint8_t>;
// what(file, its memory, its mark that something was written, its last whole contents) for the memory units and the settings
template <class What> void EachSave(RaGame* g, What what)
{
    const SaveWriting writing;                      // (all of them, not only each: platform/save_gate.h)
    DcMachine& m = *g->machine;
    for (int i = 0; i < 4; i++) what(*g->unit[i], m.vmu[i].data, m.vmu[i].changed, &m.vmu[i].pass);
    what(*g->settings, m.flash, g->settings_changed, static_cast<Bytes*>(nullptr));
}
void SaveChanges(RaGame* g)
{
    const uint64_t now = g->machine->now();
    EachSave(g, [&](DcSaveFile& f, Bytes& data, bool& changed, Bytes* pass) { f.Tick(data, changed, now, pass); });
}
bool SavesThrough(RaGame* g)
{
    bool all = true;
    EachSave(g, [&](DcSaveFile& f, Bytes&, bool&, Bytes*) { all = all && f.Through(); });
    return all;
}
void Abandon(RaGame* g)
{
    EachSave(g, [](DcSaveFile& f, Bytes& data, bool& changed, Bytes* pass) { f.Abandon(data, changed, pass); });
}
// The program has left the console. By itself: nothing more comes, so all it wrote counts. Crashed: only what it had
// finished, and a save's parts follow each other faster than this
void SaveLast(RaGame* g, bool crashed)
{
    const uint64_t now = g->machine->now();
    EachSave(g, [&](DcSaveFile& f, Bytes& data, bool& changed, Bytes* pass) {
        if (crashed && (changed || f.Quiet(now) < DC_CLOCK / 10)) f.Abandon(data, changed, pass);
        else f.Flush(data, changed, now);
    });
}

// Where the interpreter had to begin, for the next build: added to what earlier sessions found. Only places inside the
// program's file: the build can't make anything of others. Written only when it grows (the hub offers a new build then).
void WriteMissed(const RaGame* g)
{
    if (!g->compiled || g->missed_file.empty()) return;
    const auto read = [](const std::string& text, std::set<uint32_t>& to) {
        for (size_t at = 0; at < text.size(); at = text.find('\n', at) == std::string::npos ? text.size() : text.find('\n', at) + 1)
            if (unsigned a; std::sscanf(text.c_str() + at, "start %8x", &a) == 1) to.insert(a);
    };
    std::set<uint32_t> known, found;
    {
        std::ifstream in(g->missed_file, std::ios::binary);
        read(std::string(std::istreambuf_iterator<char>(in), {}), known);
    }
    read(g->machine->NativeReport(), found);
    const size_t before = known.size();
    for (const uint32_t a : found)
        if (a >= DC_PROGRAM_AT && a < DC_PROGRAM_AT + g->program.size() && !(a & 1)) known.insert(a);
    if (known.size() == before) return;
    fs::path fresh = g->missed_file;
    fresh += ".new";
    std::error_code ec;
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        char line[32];
        for (const uint32_t a : known) std::snprintf(line, sizeof line, "start %08X\n", a), out << line;
        if (!out.flush()) ec = std::make_error_code(std::errc::io_error);
    }
    if (!ec) fs::rename(fresh, g->missed_file, ec);
    if (ec) fs::remove(fresh, ec), Say(g, RA_LOG_WARN, "the list of code to build next time couldn't be written");
    else Say(g, RA_LOG_INFO, std::to_string(known.size() - before) + " more places of the program can be compiled the next time it is built");
}
void SayCompiled(const RaGame* g)
{
    if (!g->compiled) return;
    const std::string report = g->machine->NativeReport();
    Say(g, RA_LOG_INFO, report.substr(0, report.find('\n')));
}

// The console switched on, with the program in memory. False: it can't start.
bool SwitchOn(RaGame* g)
{
    g->left = -1;
    g->samples = 0;
    g->said.clear();
    const DcBiosProgram program{g->program.data(), uint32_t(g->program.size())};
    // (a disc's program too: dc_disc.h has found it, and it is the one the build step got)
    const int why = g->calls->Start(&program);
    if (why == DC_START_OK && !g->boot.empty()) g->machine->LoadRam(kBootAt, g->boot.data(), g->boot.size());
    if (why == DC_START_OK) return true;
    Say(g, RA_LOG_ERROR, "the program can't be started (" + std::to_string(why) + ")");
    Tell(g, "Dreamcast", "This program can't be started. The log says more.");
    return false;
}

void Show(RaGame* g)
{
    RaFrame f{};
    f.struct_size = sizeof f;
    f.kind = RA_FRAME_CPU_BGRA8;
    f.width = uint32_t(g->width), f.height = uint32_t(g->height);
    f.aspect = 4.0f / 3.0f;
    f.pixels = g->picture.data();
    f.pitch = f.width * 4;
    f.done_us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count());
    g->host->present(g->host, &f);
    g->fresh = false;
}
void Sound(RaGame* g)
{
    const DcAica& chip = g->machine->aica;          // (a round is 20 ms at most: the chip keeps nine times as much)
    while (g->samples < chip.made)
    {
        const uint32_t from = uint32_t(g->samples % DcAica::SOUND_KEPT);
        const uint32_t some = uint32_t(std::min<uint64_t>(chip.made - g->samples, DcAica::SOUND_KEPT - from));
        RaAudioBlock b{};
        b.struct_size = sizeof b;
        b.format = RA_SAMPLES_S16;
        b.samples = chip.sound + from * 2;
        b.frames = some, b.channels = 2, b.rate = 44100;
        g->host->audio_push(g->host, &b);
        g->samples += some;
    }
}

// The program has given up the console by itself. True: it goes on (from the start).
bool GoesOn(RaGame* g)
{
    if (g->left == DC_LEAVE_RESTART)
    {
        SayOften(g, "the program starts the console again");
        SaveLast(g, false);
        return SwitchOn(g);
    }
    SaveLast(g, g->left == DC_LEAVE_CRASHED || g->left < 0);
    if (g->left == DC_LEAVE_CRASHED || g->left < 0)
    {
        Say(g, RA_LOG_ERROR, "the program has crashed");
        Tell(g, "The program stopped", "It did something the console can't go on from. That may be a fault of the program or of RecompArch; the log says more.");
    }
    else Say(g, RA_LOG_INFO, "the program has ended");
    return false;
}

void Play(RaGame* g)
{
    DcMachine& m = *g->machine;
    if (!SwitchOn(g)) return;
    g->state = RA_STATE_RUNNING;
    Clock::time_point due = Clock::now(), patience;
    bool waiting = false;                           // somebody wants a stop, a pause or a reset, and a save may not be through yet
    uint64_t until = 0;
    for (;;)
    {
        const bool wanted = g->stop || g->paused || g->reset;
        if (wanted != waiting)
        {
            waiting = wanted, until = m.now() + kSaveTime, patience = Clock::now() + std::chrono::seconds(3);
            SaveChanges(g);
        }
        if (waiting) EachSave(g, [](DcSaveFile& f, Bytes&, bool&, Bytes*) { f.Hurry(); });
        if (waiting && (SavesThrough(g) || m.now() >= until || Clock::now() >= patience))
        {
            waiting = false;
            if (!SavesThrough(g)) Say(g, RA_LOG_INFO, "the program goes on saving; its last whole save counts");
            if (g->stop) return Abandon(g);
            if (g->reset.exchange(false))
            {
                Say(g, RA_LOG_INFO, "reset");
                Abandon(g);
                if (!SwitchOn(g)) return;
                continue;
            }
            // (a paused program may be ended without a word: what is through is on the disk)
            EachSave(g, [&](DcSaveFile& f, Bytes&, bool&, Bytes* pass) { f.Meanwhile(m.now(), pass); });
            std::unique_lock l(g->lock);
            g->state = RA_STATE_PAUSED;
            g->changed.notify_all();
            g->changed.wait(l, [&] { return !g->paused || g->stop; });
            g->state = RA_STATE_RUNNING;
            due = Clock::now();
            continue;
        }
        ReadPads(g);
        const uint64_t from = m.now();
        do m.Run(m.now() + kStep), SaveChanges(g);
        while (!g->fresh && m.now() < from + kLongest && !m.stopped && !(waiting && SavesThrough(g)));
        const uint64_t passed = m.now() - from;
        if (g->stop)                                // only for the save: as fast as it goes, and nobody sees or hears it
        {
            if (m.stopped && !GoesOn(g)) return;
            m.SoundSync();
            g->fresh = false, g->samples = m.aica.made;
            continue;
        }
        m.SoundSync();                              // (nothing else may have asked for it lately)
        Sound(g);
        if (g->fresh) Show(g);
        if (m.stopped && !GoesOn(g)) return;
        if (g->fast) continue;
        // the console's own speed; after a long stop (the computer slept, say) it doesn't try to catch up
        due += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(double(passed) / double(DC_CLOCK)));
        const Clock::time_point now = Clock::now();
        if (now > due + std::chrono::milliseconds(100)) due = now;
        if (due > now + std::chrono::milliseconds(2)) std::this_thread::sleep_until(due - std::chrono::milliseconds(2));
        while (Clock::now() < due) std::this_thread::yield();
    }
}

// ---- the table's functions
int Probe(const RaHost*, const RaGameInfo* game) { return game->console && !std::strcmp(game->console, "dc") ? 1 : 0; }

bool ReadFile(const fs::path& file, std::vector<uint8_t>& data)
{
    std::error_code ec;
    if (!fs::is_regular_file(file, ec)) return false;
    const auto size = fs::file_size(file, ec);
    if (ec || size > (256u << 20)) return false;
    data.resize(size_t(size));
    std::ifstream in(file, std::ios::binary);
    in.read(reinterpret_cast<char*>(data.data()), std::streamsize(size));
    return in.good() || (in.eof() && uint64_t(in.gcount()) == size);
}

// Whether the file is a disc's image and not a program: the hub keeps an image's own name, but .bin can be both
bool IsDisc(const fs::path& file)
{
    std::string ending = file.extension().string();
    for (char& c : ending) if (c >= 'A' && c <= 'Z') c = char(c + 32);
    char first[16] = {};
    std::ifstream(file, std::ios::binary).read(first, sizeof first);
    if (!std::memcmp(first, "\x7F" "ELF", 4)) return false;
    for (const char* e : {".cue", ".gdi", ".cdi", ".chd", ".iso", ".cso", ".zso"})
        if (ending == e) return true;
    // the beginning of a whole CD sector, and the header of a disc that is kept without that
    return !std::memcmp(first, "\0\xFF\xFF\xFF", 4) || !std::memcmp(first, "SEGA SEGAKATANA", 15) || !std::memcmp(first, "MComprHD", 8);
}
// A disc: its image opened, its program (the file the build step gets, too) into `file`. False: `why` is a sentence for the player
bool OpenDisc(RaGame* g, const fs::path& path, std::vector<uint8_t>& file, std::string& why)
{
    g->disc = std::make_unique<DcImage>();
    if (!g->disc->Open(path, &why)) return false;
    RomDisc found;
    if (!DreamcastDisc(*g->disc->file, found)) return why = "This is not a Dreamcast disc.", false;
    if (found.refuse.empty()) g->boot.resize(size_t(DC_DISC_BOOT_SECTORS) * 2048);
    if (found.refuse.empty() && !g->disc->Read(uint32_t(g->disc->area.first), DC_DISC_BOOT_SECTORS, g->boot.data()))
        found.refuse = "this Dreamcast disc's start can't be read: its image is damaged or cut off";
    if (!found.refuse.empty()) return why = 'T' + found.refuse.substr(1) + '.', false;
    file = std::move(found.program);
    return true;
}

RaGame* Open(const RaHost* host, const RaGameInfo* game, char* error, size_t error_size)
{
    const auto fail = [&](const std::string& why) -> RaGame* {
        if (error && error_size) std::snprintf(error, error_size, "%s", why.c_str());
        return nullptr;
    };
    if (!game->disc_image || !*game->disc_image) return fail("There is no game file to play.");
    auto g = std::make_unique<RaGame>();
    g->host = host;
    std::vector<uint8_t> file;
    if (const fs::path path = Utf8(game->disc_image); IsDisc(path))
    {
        if (std::string why; !OpenDisc(g.get(), path, file, why)) return fail(why);
    }
    else if (!ReadFile(path, file)) return fail("The program file can't be read.");
    if (std::string why; !DcFile_Image(file, g->program, why)) return fail(why);
    char folder[4096];
    if (host->path(host, RA_PATH_SAVES, folder, sizeof folder) != RA_OK) return fail("There is no folder for saves.");
    const fs::path saves = Utf8(folder);
    if (host->path(host, RA_PATH_GAME, folder, sizeof folder) == RA_OK) g->missed_file = Utf8(folder) / "missed_code.txt";
    if (const char* v = std::getenv("RECOMP_DC_FAST")) g->fast = v[0] == '1';       // (tests)

    RaGame* const it = g.get();                     // (what the machine calls back with; it lives as long as the machine)
    g->machine = std::make_unique<DcMachine>();
    DcMachine& m = *g->machine;
    m.disc = g->disc.get();
    if (const char* v = std::getenv("RECOMP_DC_CLOCK"); !v || std::strcmp(v, "fixed")) m.clock_base = DateNow();        // (fixed: tests)
    m.log = [it](const std::string& line) { SayOften(it, line); };
    m.serial = [it](uint8_t c) {
        if (c != '\n' && it->said.size() < 400) { if (c >= ' ' && c < 127) it->said += char(c); return; }
        if (it->lines < kLinesLogged) Say(it, RA_LOG_INFO, "program: " + it->said);
        else if (it->lines == kLinesLogged) Say(it, RA_LOG_INFO, "program: (it goes on; no more of it is logged)");
        it->lines++;
        it->said.clear();
    };
    m.frame = [it](const uint32_t* dots, int width, int height) {
        it->picture.assign(dots, dots + size_t(width) * size_t(height));
        it->width = width, it->height = height, it->fresh = true;
    };
    m.leave_game = [it](int reason) { it->left = reason; };
    m.settings_changed = [it] { it->settings_changed = true; };
    const auto trouble = [it](const std::string& line) { Say(it, RA_LOG_WARN, line), Tell(it, "Saves", line); };
    for (int i = 0; i < 4; i++)
    {
        const char name[] = {'v', 'm', 'u', '_', char('a' + i), '1', '.', 'b', 'i', 'n', 0};
        DcVmu_Format(m.vmu[i]);
        g->unit[i] = std::make_unique<DcSaveFile>(saves / name, m.vmu[i].data.size(), DcVmu_Whole, trouble);
        g->unit[i]->Load(m.vmu[i].data);
        if (g->unit[i]->Locked()) return fail(std::string(kLocked) + name + ".");
        m.vmu[i].changed = false;                   // (a file only once a program has saved)
    }
    g->settings = std::make_unique<DcSaveFile>(saves / "settings.bin", DC_FLASH_SIZE, nullptr, trouble);
    g->settings->Load(m.flash);
    if (g->settings->Locked()) return fail(std::string(kLocked) + "settings.bin.");
    g->calls = std::make_unique<DcCalls>(m);

    if (!DcSetting_Compiled(host)) Say(it, RA_LOG_INFO, "compiled code is switched off: the program is interpreted");
    else if (game->game_code_lib && *game->game_code_lib)
    {
        std::string why;
        if (const DcGame* code = DcCode_Load(Utf8(game->game_code_lib), why)) m.AddParts(code->parts, code->part_count), g->compiled = true;
        else Say(it, RA_LOG_WARN, "the program's compiled code can't be used, it is interpreted: " + why);
    }
    else Say(it, RA_LOG_INFO, "there is no compiled code: the program is interpreted");
    return g.release();
}

// Runs the program to its end. The console has a thread of its own, so that a slow window never slows it.
int Start(RaGame* g)
{
    std::thread console([g] {
        try { Play(g); }
        catch (const std::exception& e) { Say(g, RA_LOG_ERROR, e.what()), SaveLast(g, true); }
        SayCompiled(g);
        WriteMissed(g);
        std::lock_guard l(g->lock);
        g->state = RA_STATE_STOPPING;
        g->ended = true;
        g->changed.notify_all();
    });
    for (std::unique_lock l(g->lock); !g->ended;)
    {
#ifdef _WIN32
        l.unlock();                                 // the host's window lives on this thread
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
        for (MSG message; PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE);)
        {
            if (message.message == WM_QUIT)
            {
                l.lock();                           // (or a console about to wait in a pause could miss it)
                g->stop = true;
                g->changed.notify_all();
                l.unlock();
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        l.lock();
#else
        g->changed.wait(l);
#endif
    }
    console.join();
    return RA_OK;
}
int Pause(RaGame* g, int paused)
{
    std::unique_lock l(g->lock);
    g->paused = paused != 0;
    g->changed.notify_all();
    if (paused) g->changed.wait_for(l, std::chrono::seconds(4), [&] { return g->state == RA_STATE_PAUSED || g->ended; });
    return RA_OK;
}
RaRunState State(RaGame* g) { return RaRunState(g->state.load()); }
int Reset(RaGame* g) { return g->reset = true, RA_OK; }
// Returns once the saves are written: the host ends the process right after this.
int Stop(RaGame* g)
{
    std::unique_lock l(g->lock);
    g->stop = true;
    g->changed.notify_all();
    if (g->state == RA_STATE_STARTING) return RA_OK;
    return g->changed.wait_for(l, std::chrono::seconds(8), [&] { return g->ended; }) ? RA_OK : RA_ERR_FAILED;
}
}

extern "C" RA_FAMILY_EXPORT const RaFamily* ra_family_get(uint32_t abi)
{
    static const RaFamily family = [] {
        RaFamily f{};
        f.struct_size = sizeof f;
        f.abi = RA_FAMILY_ABI;
        f.id = "dc";
        f.name = "Dreamcast";
        f.settings = kDcSettings;
        f.setting_count = uint32_t(std::size(kDcSettings));
        f.probe = Probe;
        f.open = Open;
        f.start = Start;
        f.pause = Pause;
        f.state = State;
        f.reset = Reset;
        f.stop = Stop;
        return f;
    }();
    return abi == RA_FAMILY_ABI ? &family : nullptr;
}
