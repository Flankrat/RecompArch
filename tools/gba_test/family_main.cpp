// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gba_family_test: the Game Boy Advance family as the hub drives it, with a made-up hub, on programs of our
// own (family_programs.py): each compiled into a library as a player's PC does it, and interpreted. What the small
// consoles' kit does for every console (backups, a busy save, waiting for real time) recomparch_gb_family_test checks.
//
// Usage: recomparch_gba_family_test
//        recomparch_gba_family_test --compare <game.gba> --library <file> [--pictures N] [--seed N | --pad <file>] [--save <file>]
//                                   [--missed <file>] [--shots <folder> [--every N]] [--plant N] [--time]
//   --compare: the game on two consoles, one with its compiled code and one interpreted, with the same random buttons
//     (--seed 0: none): after every picture the picture, the sound, the save and all of the console's memory must be equal.
//     --pad: these buttons instead; lines of "<picture> <buttons, hex, as gba_console.h numbers them>", each held until the next.
//     --save: what the cartridge holds at the start. --missed: adds the code that ran uncompiled to this list.
//     --shots: every N-th picture as .ppm. --plant: spoil one byte of the compiled side's memory after N pictures (the run
//     must fail). --time: then each alone, without comparing.
#include "gameboy/gba_console.h"
#include "gameboy/gba_family.h"
#include "retro/retro_family.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

namespace
{
int s_checks = 0, s_failed = 0;
std::string s_now;   // which program, and compiled or not
void Check(bool ok, const char* what)
{
    s_checks++;
    if (!ok) s_failed++, std::printf("FAILED: %s%s\n", s_now.c_str(), what);
}

// ---- the made-up hub
struct Hub
{
    std::mutex lock;
    fs::path game;
    std::map<std::string, std::string> settings;
    RaPad pad{};
    uint64_t pictures = 0, sound = 0, loud = 0;
    uint32_t rate = 0, w = 0, h = 0;
    std::vector<uint32_t> last;
    std::vector<uint32_t> firsts;     // the first point of every picture
    std::string log;
} s_hub;

std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return { u.begin(), u.end() };
}
int Path(const RaHost*, RaPathKind kind, char* out, size_t n)
{
    fs::path p = s_hub.game;
    if (kind == RA_PATH_SAVES) p /= "saves";
    fs::create_directories(p);
    std::snprintf(out, n, "%s", Utf8(p).c_str());
    return RA_OK;
}
const char* Setting(const RaHost*, const char* key)
{
    std::lock_guard g(s_hub.lock);
    auto it = s_hub.settings.find(key);
    return it == s_hub.settings.end() ? nullptr : it->second.c_str();
}
int Present(const RaHost*, const RaFrame* f)
{
    std::lock_guard g(s_hub.lock);
    s_hub.pictures++;
    s_hub.w = f->width;
    s_hub.h = f->height;
    s_hub.last.resize((size_t)f->width * f->height);
    for (uint32_t y = 0; y < f->height; y++)
        std::memcpy(&s_hub.last[(size_t)y * f->width], (const char*)f->pixels + (size_t)y * f->pitch, f->width * 4u);
    s_hub.firsts.push_back(s_hub.last[0]);
    return RA_OK;
}
int Audio(const RaHost*, const RaAudioBlock* b)
{
    std::lock_guard g(s_hub.lock);
    s_hub.sound += b->frames;
    s_hub.rate = b->rate;
    for (uint32_t i = 0; i < b->frames * b->channels; i++) s_hub.loud += std::abs(((const int16_t*)b->samples)[i]) > 200;
    return RA_OK;
}
int Pad(const RaHost*, uint32_t port, RaPad* out)
{
    std::lock_guard g(s_hub.lock);
    if (port) return RA_ERR_ARGS;
    *out = s_hub.pad;
    return RA_OK;
}
int Rumble(const RaHost*, uint32_t, uint16_t, uint16_t) { return RA_OK; }
void Log(const RaHost*, RaLogLevel, const char*, const char* text)
{
    std::lock_guard g(s_hub.lock);
    s_hub.log += std::string(text) + "\n";
}
void Notice(const RaHost*, RaNoticeKind, const char*, const char* text) { Log(nullptr, RA_LOG_INFO, "", text); }

RaHost MakeHost()
{
    RaHost h{};
    h.struct_size = sizeof(h);
    h.abi = RA_FAMILY_ABI;
    h.path = Path;
    h.setting = Setting;
    h.present = Present;
    h.audio_push = Audio;
    h.pad = Pad;
    h.rumble = Rumble;
    h.log = Log;
    h.notice = Notice;
    return h;
}
const RaHost s_host = MakeHost();

using Bytes = std::vector<uint8_t>;
void Write(const fs::path& p, const Bytes& d)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write((const char*)d.data(), (std::streamsize)d.size());
}
Bytes Read(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
}
int At(const Bytes& d, size_t i) { return i < d.size() ? d[i] : -1; }

const fs::path kMade = GBA_FAMILY_TEST;
Bytes Rom(const std::string& name) { return Read(kMade / "roms" / (name + ".gba")); }
std::string Library(const std::string& name) { return Utf8(kMade / "lib" / (name + GBA_LIBRARY_END)); }

struct Session
{
    RaGame* game = nullptr;
    std::thread thread;
    char error[512] = {};
    const RaFamily* family = Gba_Family(RA_FAMILY_ABI);

    bool Open(const fs::path& install, const std::string& library = "")
    {
        static std::string dir, lib;
        Close();   // (a session opened again: the game before goes first)
        dir = Utf8(install);
        lib = library;
        RaGameInfo info{};
        info.struct_size = sizeof(info);
        info.game_id = "GBA00000000";
        info.console = "gba";
        info.core = "core_gba";
        info.install_dir = dir.c_str();
        info.game_code_lib = lib.c_str();
        if (!family->probe(&s_host, &info)) return false;
        error[0] = 0;
        game = family->open(&s_host, &info, error, sizeof(error));
        return game != nullptr;
    }
    void Start() { thread = std::thread([this] { family->start(game); }); }
    void Stop()
    {
        if (!game) return;   // (it never opened: said already)
        family->stop(game);
        if (thread.joinable()) thread.join();
    }
    void Close()
    {
        if (game && thread.joinable()) Stop();
        RetroFamily_Close(game);
        game = nullptr;
    }
    ~Session() { Close(); }
};

void SetEnv(const char* name, const std::string& value)
{
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}
void Fast(bool on) { SetEnv("RECOMP_RETRO_FAST", on ? "1" : "0"); }   // (no waiting for real time)

uint64_t Pictures()
{
    std::lock_guard g(s_hub.lock);
    return s_hub.pictures;
}
bool WaitPictures(uint64_t more)
{
    const uint64_t want = Pictures() + more;
    for (int i = 0; i < 6000 && Pictures() < want; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return Pictures() >= want;
}
uint32_t Shown()
{
    std::lock_guard g(s_hub.lock);
    return s_hub.last.empty() ? 0 : s_hub.last[0];
}
// A colour of the console (5 bits each, red lowest) as the picture must hold it: 5 bits spread over 8
uint32_t Colour(uint32_t c)
{
    const auto wide = [](uint32_t v) { return v << 3 | v >> 2; };
    return 0xFF000000u | wide(c & 31) << 16 | wide(c >> 5 & 31) << 8 | wide(c >> 10 & 31);
}
void Hold(const std::function<void(RaPad&)>& set)
{
    std::lock_guard g(s_hub.lock);
    s_hub.pad = {};
    s_hub.pad.connected = 1;
    set(s_hub.pad);
}
void Forget()
{
    std::lock_guard g(s_hub.lock);
    s_hub.log.clear();
    s_hub.firsts.clear();
    s_hub.pictures = s_hub.sound = s_hub.loud = 0;
}
bool Said(const char* text)
{
    std::lock_guard g(s_hub.lock);
    return s_hub.log.find(text) != std::string::npos;
}
fs::path Install(const fs::path& root, const std::string& name, const Bytes& rom)
{
    s_hub.game = root / name;
    Write(s_hub.game / "game" / kRetroGameFile, rom);
    return s_hub.game / "game";
}

// ---- the family's own: names, picture, sound, buttons, settings, pause, stop
void Basics(const fs::path& root, bool compiled)
{
    const RaFamily* f = Gba_Family(RA_FAMILY_ABI);
    Check(f && !Gba_Family(RA_FAMILY_ABI + 1), "only this program's interface version");
    if (!f) return;
    Check(!std::strcmp(f->id, "advance"), "its settings' section isn't the GameCube link's [GBA]");
    for (const char* core : { "core_gc_wii", "core_gb", "core_nds" })
    {
        RaGameInfo other{};
        other.core = core;
        Check(!f->probe(&s_host, &other), "another console's game isn't its own");
    }
    s_hub.settings.clear();
    s_hub.pad = {};
    Forget();
    const fs::path install = Install(root, compiled ? "PlainC" : "PlainI", Rom("plain"));
    Session s;
    Check(s.Open(install, compiled ? Library("plain") : ""), "opens a game file");
    if (!s.game) return;
    Check(f->state(s.game) == RA_STATE_STARTING, "open doesn't run it");
    Check(Said("Playing without its compiled code") == !compiled, "whether it plays with its compiled code is said");
    const auto t0 = std::chrono::steady_clock::now();
    s.Start();
    Check(WaitPictures(60), "pictures come");
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    Check(took > 0.8, "at the console's speed, not faster");
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.w == 240 && s_hub.h == 160 && s_hub.rate == 32768, "the picture's size and the sound's rate");
        // 280896 cycles a picture, 512 a sample: 548.6
        const double each = (double)s_hub.sound / (double)s_hub.pictures;
        Check(s_hub.loud > 10000 && std::abs(each - 548.625) < 12, "sound comes with them, as much as fits");
        Check(s_hub.last.back() == s_hub.last[0], "the picture is filled to its last point");
    }
    // each button, from each place it can come from: which bit of the console's it is
    struct Case { const char* what; std::function<void(RaPad&)> set; uint32_t bits; };
    const Case cases[] = {
        { "nothing", [](RaPad&) {}, 0 },
        { "A", [](RaPad& p) { p.buttons = 0x1000; }, 1 },          { "B for A", [](RaPad& p) { p.buttons = 0x2000; }, 1 },
        { "X", [](RaPad& p) { p.buttons = 0x4000; }, 2 },          { "Y", [](RaPad& p) { p.buttons = 0x8000; }, 2 },
        { "Select", [](RaPad& p) { p.buttons = 0x0020; }, 4 },     { "Start", [](RaPad& p) { p.buttons = 0x0010; }, 8 },
        { "right", [](RaPad& p) { p.buttons = 0x0008; }, 0x10 },   { "left", [](RaPad& p) { p.buttons = 0x0004; }, 0x20 },
        { "up", [](RaPad& p) { p.buttons = 0x0001; }, 0x40 },      { "down", [](RaPad& p) { p.buttons = 0x0002; }, 0x80 },
        { "right shoulder", [](RaPad& p) { p.buttons = 0x0200; }, 0x100 },
        { "left shoulder", [](RaPad& p) { p.buttons = 0x0100; }, 0x200 },
        { "right trigger", [](RaPad& p) { p.rt = 200; }, 0x100 },  { "left trigger", [](RaPad& p) { p.lt = 200; }, 0x200 },
        { "stick right", [](RaPad& p) { p.lx = 20000; }, 0x10 },   { "stick left", [](RaPad& p) { p.lx = -20000; }, 0x20 },
        { "stick up", [](RaPad& p) { p.ly = 20000; }, 0x40 },      { "stick down", [](RaPad& p) { p.ly = -20000; }, 0x80 },
        { "a stick hardly moved", [](RaPad& p) { p.lx = 5000, p.ly = -5000, p.lt = p.rt = 20; }, 0 },
        { "left and right at once", [](RaPad& p) { p.buttons = 0x000C | 0x1000; }, 1 },
        { "up and down at once", [](RaPad& p) { p.buttons = 0x0003 | 0x1000; }, 1 },
        { "eight at once", [](RaPad& p) { p.buttons = 0x5000 | 0x0330 | 0x0009; }, 0x35F },
        { "a pad that isn't connected", [](RaPad& p) { p.buttons = 0x1000, p.connected = 0; }, 0 },
    };
    for (const Case& c : cases)
    {
        Hold(c.set);
        WaitPictures(4);
        Check(Shown() == Colour(c.bits), c.what);
    }
    // colours: plain unless asked for, and changed while playing
    Hold([](RaPad& p) { p.buttons = 0x5000 | 0x0330 | 0x0009; });
    WaitPictures(4);
    const uint32_t plain = Shown();
    {
        std::lock_guard g(s_hub.lock);
        s_hub.settings["advance.screen_colours"] = "1";
        s_hub.settings["gba.screen_colours"] = "0";
    }
    f->apply_settings(s.game);
    WaitPictures(4);
    const uint32_t soft = Shown();
    Check(soft != plain && soft >> 24 == 0xFF && (soft >> 16 & 0xFF) <= (plain >> 16 & 0xFF), "the screen's colours, set while playing");
    {
        std::lock_guard g(s_hub.lock);
        s_hub.settings["advance.screen_colours"] = "0";
    }
    f->apply_settings(s.game);
    WaitPictures(4);
    Check(Shown() == plain, "and the plain ones back");

    char status[128] = {};
    int answered = RA_ERR_UNSUPPORTED;
    for (int i = 0; i < 6000 && answered != RA_OK; i++, std::this_thread::sleep_for(std::chrono::milliseconds(5)))
        answered = f->status(s.game, status, sizeof(status));
    const double share = std::strlen(status) > 9 ? std::atof(status + 9) : -1;
    Check(answered == RA_OK && (compiled ? share > 95 : share == 0), "the status line says how much is compiled");

    f->pause(s.game, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    const uint64_t held = Pictures();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    Check(Pictures() == held && f->state(s.game) == RA_STATE_PAUSED, "pause holds it");
    f->pause(s.game, 0);
    Check(WaitPictures(3), "and lets it go on");
    f->pause(s.game, 1);
    s.Stop();
    f->stop(s.game);
    const Bytes list = Read(s_hub.game / kRetroMissedFile);
    const std::string noted(list.begin(), list.end());
    // (without any library there is nothing to note either: the next build finds this code by itself)
    Check(noted.empty(), "no code is missing");
    Check(!fs::exists(s_hub.game / "saves" / (Utf8(s_hub.game.filename()) + ".sav")), "a game that keeps nothing gets no save file");
}

// ---- saves
struct Kind
{
    const char* name;
    size_t size, counter;   // the file's size, and where the program counts its starts
};
const Kind kKinds[] = { { "sram", 0x8000, 0 },          { "flash64", 0x10000, 0 },     { "flash128", 0x20000, 0x10000 },
                        { "eeprom512", 0x200, 0x1F8 },  { "eeprom8k", 0x2000, 0x1FF8 } };

void PlayFor(Session& s, const fs::path& install, const std::string& library, uint64_t pictures)
{
    if (!s.Open(install, library))
    {
        Check(false, "it opens");
        return;
    }
    s.Start();
    WaitPictures(pictures);
}

void Saves(const fs::path& root, bool compiled)
{
    for (const Kind& k : kKinds)
    {
        s_now = std::string(k.name) + (compiled ? ", compiled: " : ", interpreted: ");
        const std::string library = compiled ? Library(k.name) : "", name = std::string(k.name) + (compiled ? "C" : "I");
        const fs::path install = Install(root, name, Rom(k.name)), save = s_hub.game / "saves" / (name + ".sav");
        const auto start = [&](uint64_t pictures = 12) {
            Session s;
            PlayFor(s, install, library, pictures);
        };
        start();
        Bytes d = Read(save);
        Check(d.size() == k.size, "the save has its kind's size");
        Check(At(d, k.counter) == 0, "the first start is counted (from FF, empty memory)");
        d.empty() ? void() : (void)(d[k.counter] = 0xFF);
        // (the EEPROM programs write a whole block of 8)
        const size_t rest = k.size <= 0x2000 ? 7 : 0;
        bool empty = true;
        for (size_t i = 0; i < d.size(); i++) empty = empty && (d[i] == 0xFF || (i > k.counter && i <= k.counter + rest && d[i] == 0x5A));
        Check(empty, "nothing else is written");
        start();
        Check(At(Read(save), k.counter) == 1, "the save is loaded, and written again");
        {
            Session s;
            PlayFor(s, install, library, 45);
            Check(At(Read(save), k.counter) == 2, "it is written while playing, once it is quiet");
            if (s.game) s.family->reset(s.game);
            WaitPictures(12);
        }
        Check(At(Read(save), k.counter) == 3, "reset starts the program again and keeps the cartridge's memory");

        // files that aren't as they should be
        d = Read(save);
        const auto with = [&](Bytes file, const char* what, int counter) {
            Write(save, file);
            start();
            const Bytes now = Read(save);
            Check(At(now, k.counter) == counter, what);
            Check(now.size() >= k.size, "and is whole again");
        };
        Bytes cut(d.begin(), d.begin() + (std::ptrdiff_t)(d.size() * 3 / 4));
        with(cut, "a file cut short: what is left counts, the rest is empty", k.counter < cut.size() ? 4 : 0);
        Bytes odd(d.begin(), d.begin() + 5);
        with(odd, "a file of five bytes", k.counter < 5 ? 4 : 0);
        Bytes longer = d;
        longer.resize(3u << 20, 0x11);
        with(longer, "a file far too long", 4);
        Check(Read(save).size() <= 0x20010, "nor is the rest carried along");
        Bytes noise(k.size);
        uint32_t r = 77;
        for (uint8_t& b : noise) r = r * 1103515245u + 12345u, b = (uint8_t)(r >> 16);
        const int next = (noise[k.counter] + 1) & 0xFF;
        with(noise, "a file full of noise", next);
        Bytes same = Read(save);
        noise[k.counter] = (uint8_t)next;
        const size_t block = k.name[0] == 'e' ? 8 : k.name[0] == 'f' ? 0x1000 : 1;   // (what is written or cleared with it)
        bool kept = same.size() == noise.size();
        for (size_t i = 0; kept && i < noise.size(); i++) kept = i / block == k.counter / block || same[i] == noise[i];
        Check(kept, "everything the game doesn't write stays as it was");
        // the bytes of a clock behind the save (another emulator's file) do no harm
        Bytes clock = d;
        clock.resize(d.size() + 16, 0x22);
        with(clock, "a file with a clock's 16 bytes behind it", 4);
        Check(Read(save).size() == clock.size(), "which stay behind it");
        size_t backups = 0;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(s_hub.game / "save_backups", ec)) backups += e.is_regular_file(ec);
        Check(backups > 0, "the files before are backed up");
    }
    s_now.clear();
}

// A game that asks for its save and changes nothing: no file is made, and one that is there stays as it is, backups and all
void OnlyLooked(const fs::path& root)
{
    s_now = "look: ";
    const fs::path install = Install(root, "Look", Rom("look")), save = s_hub.game / "saves" / "Look.sav";
    {
        Session s;
        PlayFor(s, install, Library("look"), 45);
    }
    Check(!fs::exists(save), "finding out which kind of memory it is makes no file");
    const Bytes half(0x4000, 0x33);
    Write(save, half);
    {
        Session s;
        PlayFor(s, install, Library("look"), 45);
    }
    Check(Read(save) == half && !fs::exists(s_hub.game / "save_backups"), "nor does it touch the one there is");
    s_now.clear();
}

// ---- code: what fits, what doesn't
void CodeFiles(const fs::path& root)
{
    s_hub.pad = {};
    s_hub.settings.clear();
    const fs::path install = Install(root, "Code", Rom("plain"));
    const auto plays = [&](const std::string& library, const char* said, const char* what) {
        Forget();
        Session s;
        PlayFor(s, install, library, 5);
        Hold([](RaPad& p) { p.buttons = 0x1000; });
        WaitPictures(4);
        Check(Shown() == Colour(1) && Said(said), what);
        s.Stop();
        Check(Said("instructions: 0.00 % compiled"), "and nothing of it is used");
    };
    plays(Library("sram"), "made from another ROM", "the code of another game");
    plays(Utf8(root / "gone.dll"), "isn't built", "a library that isn't there");
    Write(root / "text.dll", Bytes(200, 'x'));
    plays(Utf8(root / "text.dll"), "build it again", "a library that isn't one");
    s_hub.settings["advance.compiled"] = "0";
    plays(Library("plain"), "what its settings ask for", "compiled code switched off");
    s_hub.settings.clear();

    // code the recompiler couldn't see: interpreted, and noted for the next build
    Forget();
    const fs::path hidden = Install(root, "Hidden", Rom("hidden"));
    {
        Session h;
        PlayFor(h, hidden, Library("hidden"), 8);
        Check(Shown() == Colour(1), "a program that jumps where nobody could see it");
        h.Stop();
    }
    const Bytes list = Read(s_hub.game / kRetroMissedFile);
    const std::string noted(list.begin(), list.end());
    Check(noted.find("\narm7 rom ") != std::string::npos && noted.find("\narm7 rom ") == noted.rfind("\narm7 "), "the code that is missing is noted, once");

    // code in RAM: interpreted, and that is counted as what it is
    Forget();
    const fs::path ram = Install(root, "Ram", Rom("ram"));
    Session s;
    PlayFor(s, ram, Library("ram"), 8);
    Check(Shown() == Colour(1), "a program that goes on in RAM");
    s.Stop();
    Check(Said("% from RAM") && !Said(" 0.00 % from RAM"), "its share is told");
}

// ---- the console's system calls without a file of the console
void SystemCalls(const fs::path& root)
{
#ifndef _WIN32
    // An mGBA the player has installed may be set to use a start-up file: neither its settings nor the file may be looked at.
    // This one (our own, 16 KB of endless loops) would hang every call. (Windows: mGBA asks the system for the folder,
    // so nothing can be put in its way here)
    Bytes loops;
    for (int i = 0; i < 0x1000; i++) loops.insert(loops.end(), { 0xFE, 0xFF, 0xFF, 0xEA });
    Write(root / "config" / "mgba" / "loops.bin", loops);
    const std::string text = "useBios=1\nskipBios=0\nmute=1\ngba.bios=" + Utf8(root / "config" / "mgba" / "loops.bin") +
                             "\nbios=" + Utf8(root / "config" / "mgba" / "loops.bin") + "\n";
    Write(root / "config" / "mgba" / "config.ini", Bytes(text.begin(), text.end()));
    SetEnv("XDG_CONFIG_HOME", Utf8(root / "config"));
#endif
    for (bool compiled : { true, false })
    {
        s_now = compiled ? "wait, compiled: " : "wait, interpreted: ";
        const fs::path install = Install(root, compiled ? "WaitC" : "WaitI", Rom("wait"));
        Forget();
        Session s;
        PlayFor(s, install, compiled ? Library("wait") : "", 40);
        s.Stop();
        std::lock_guard g(s_hub.lock);
        bool counts = s_hub.firsts.size() >= 40;
        for (size_t i = 4; counts && i < 31; i++) counts = s_hub.firsts[i] == Colour((uint32_t)(i - 4) + (s_hub.firsts[4] >> 19 & 31));
        Check(counts, "it wakes once a picture, and divides right");
        Check(s_hub.loud > 1000, "with sound");
    }
    s_now.clear();
}

// ---- the console itself: what the hub's way of driving it can't show
void Console()
{
    const Bytes rate = Rom("rate"), plain = Rom("plain");
    const char* why = nullptr;
    GbaConsole* g = gba_console_new(rate.data(), rate.size(), nullptr, &why);
    Check(g && gba_console_sound_rate(g) == 32768 && std::abs(gba_console_rate() - 59.7275) < 0.001, "the rates at the start");
    if (!g) return;
    const int16_t* p = nullptr;
    const auto run = [&](unsigned pads, int pictures) {
        size_t n = 0;
        for (int i = 0; i < pictures; i++)
        {
            gba_console_run(g, pads);
            n = gba_console_sound(g, &p);
        }
        return n;
    };
    size_t n = run(0, 5);
    Check(n >= 546 && n <= 550, "sound for one picture");
    n = run(GBA_PAD_START, 1);
    Check(gba_console_sound_rate(g) == 65536 && n > 1088 && n < 1106, "a change to twice the rate: the whole picture's sound at the new one");
    int jump = 0;
    for (size_t i = 1; i < n; i++) jump += p[i * 2] != p[i * 2 - 2];
    Check(jump > 2 && jump < 200, "and it is still the same tone");
    n = run(GBA_PAD_START, 5);
    Check(n >= 1094 && n <= 1100, "and from then on");
    n = run(0, 1);
    Check(gba_console_sound_rate(g) == 32768 && n > 540 && n < 556, "and back");
    // nobody fetches the sound: no harm
    for (int i = 0; i < 400; i++) gba_console_run(g, i & 1 ? GBA_PAD_START : 0);
    n = gba_console_sound(g, &p);
    Check(n > 0 && n < 1200, "sound that nobody fetched is let go");
    // two at once, one with other buttons
    GbaConsole* h = gba_console_new(plain.data(), plain.size(), nullptr, &why);
    for (int i = 0; h && i < 5; i++) gba_console_run(g, GBA_PAD_B), gba_console_run(h, GBA_PAD_L | GBA_PAD_A);
    Check(h && gba_console_picture(g)[0] == Colour(2) && gba_console_picture(h)[0] == Colour(0x201), "two consoles side by side");
    // the save's mark: it moves with the contents only
    gba_console_free(h);
    gba_console_free(g);
    const Bytes sram = Rom("sram");
    g = gba_console_new(sram.data(), sram.size(), nullptr, &why);
    const uint64_t before = gba_console_save_mark(g);
    Check(gba_console_save_size(g) == 0, "nothing is known to be kept before the game asks for it");
    gba_console_run(g, 0);
    gba_console_run(g, 0);
    const uint64_t after = gba_console_save_mark(g);
    gba_console_run(g, 0);
    Check(after == before + 1 && gba_console_save_mark(g) == after, "the save's mark moves once for one change");
    gba_console_free(g);
    // a program that sleeps for good, and one of nothing at all: every run must come back
    for (const bool asleep : { true, false })
    {
        Bytes odd = plain;
        odd.resize(0x1000);
        const uint32_t code[] = { 0xE3A00301, 0xE2800C02, 0xE3A01000, 0xE1C010B0, 0xE1C010B8, 0xEF020000, 0xEAFFFFFD };
        if (asleep) std::memcpy(&odd[0xC0], code, sizeof(code));
        else std::fill(odd.begin() + 0xC0, odd.end(), (uint8_t)0xFF);
        g = gba_console_new(odd.data(), odd.size(), nullptr, &why);
        for (int i = 0; g && i < 30; i++) gba_console_run(g, 0x3FF);
        Check(g != nullptr, asleep ? "a program that sleeps for good" : "a program of nothing");
        gba_console_free(g);
    }
}

// ---- a cartridge mGBA knows by the four letters in its header: 128 KB of Flash and a clock are there from the start
void KnownCartridge()
{
    s_now = "known cartridge: ";
    Bytes rom = Rom("flash128");
    std::memcpy(&rom[0xAC], "BPEE", 4);
    rom[0xBD] = 0;
    for (int i = 0xA0; i < 0xBD; i++) rom[0xBD] = (uint8_t)(rom[0xBD] - rom[i]);
    rom[0xBD] = (uint8_t)(rom[0xBD] - 0x19);
    const size_t counter = 0x10000, flash = 0x20000, clock = 16;
    const char* why = nullptr;
    GbaConsole* g = gba_console_new(rom.data(), rom.size(), nullptr, &why);
    Check(g != nullptr, "it opens");
    if (!g) return;
    const auto save = [&] {
        Bytes b(flash + 4 * clock);
        b.resize(gba_console_save_read(g, b.data(), b.size()));
        return b;
    };
    const auto run = [&](int pictures) { for (int i = 0; i < pictures; i++) gba_console_run(g, 0); };
    Check(save().size() == flash + clock, "the clock's bytes are there before anything has been written");
    run(4);
    Check(At(save(), counter) == 0, "the first start is counted");
    // files too short for it: what is there counts, the rest is empty memory
    for (const size_t size : { size_t(5), size_t(0x200), size_t(0x8000), size_t(0x10000) })
    {
        const Bytes file(size, 0x33);
        const uint64_t mark = gba_console_save_mark(g);
        Check(gba_console_save_write(g, file.data(), file.size()), "a short file is taken");
        const Bytes now = save();
        bool right = now.size() == flash + clock;
        for (size_t i = 0; right && i < flash; i++) right = now[i] == (i < size ? 0x33 : 0xFF);
        Check(right, "the rest of a short file is empty memory, not zeros");
        Check(gba_console_save_mark(g) == mark + 1, "and that alone is no change");
    }
    // loaded while a game runs: the console starts anew with it
    Bytes file(flash, 0xFF);
    file[counter] = 6;
    run(4);
    gba_console_save_write(g, file.data(), file.size());
    run(4);
    Check(At(save(), counter) == 7, "a save that is loaded starts the program again");
    // a file far too long: its next bytes aren't a clock's
    file.resize(flash + 0x1000, 0x44);
    gba_console_save_write(g, file.data(), file.size());
    const Bytes now = save();
    Check(now.size() == flash + clock && now[flash] != 0x44 && now[flash + clock - 1] != 0x44, "stray bytes are no clock");
    gba_console_free(g);
    s_now.clear();
}

// ---- files that aren't games
void BadFiles(const fs::path& root)
{
    Session s;
    const auto refused = [&](const char* name, const Bytes& file, const char* said, const char* what) {
        const fs::path install = Install(root, name, file);
        Check(!s.Open(install) && std::strstr(s.error, said), what);
    };
    refused("Small", Bytes(0xBF, 0x96), "too small", "a file too small to be a game");
    refused("Other", Bytes(0x8000, 0), "isn't a Game Boy Advance game", "another file");
    Check(!s.Open(root / "Nothing") && std::strstr(s.error, "can't be read"), "no file at all");
    Bytes big((32u << 20) + 1);
    big[0xB2] = 0x96;
    refused("Big", big, "too big", "a file larger than the console can address");
    big.resize(32u << 20);
    std::memcpy(big.data(), Rom("plain").data(), Rom("plain").size());
    const fs::path install = Install(root, "Full", big);
    Check(s.Open(install), "the largest there can be");
    s.Close();
    Bytes megabyte(1u << 20);   // (mGBA keeps a copy of its own of these)
    std::memcpy(megabyte.data(), Rom("plain").data(), Rom("plain").size());
    PlayFor(s, Install(root, "Megabyte", megabyte), "", 3);
    s.Close();
}

// ---- --compare
void* Load(const char* library)
{
#ifdef _WIN32
    return (void*)LoadLibraryW(fs::path(std::u8string(library, library + std::strlen(library))).c_str());
#else
    return dlopen(library, RTLD_NOW | RTLD_LOCAL);
#endif
}
const GbaGame* CodeOf(const char* library)
{
    void* l = Load(library);
    if (!l) return nullptr;
#ifdef _WIN32
    const auto get = (GbaGetGame)(void*)GetProcAddress((HMODULE)l, GBA_LIBRARY_EXPORT);
#else
    const auto get = (GbaGetGame)dlsym(l, GBA_LIBRARY_EXPORT);
#endif
    return get ? get() : nullptr;
}
void Shot(const uint32_t* p, const fs::path& file)
{
    std::ofstream f(file, std::ios::binary);
    f << "P6 240 160 255\n";
    for (int i = 0; i < GBA_WIDTH * GBA_HEIGHT; i++) f << (char)(p[i] >> 16) << (char)(p[i] >> 8) << (char)p[i];
}
// Buttons as somebody might press them: a direction and a button for a while, Start now and then
struct Hands
{
    uint32_t seed;
    unsigned held = 0;
    int left = 0;
    std::map<long, unsigned> script;   // (--pad)
    long picture = 0;
    uint32_t Next()
    {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        return seed ^= seed << 5;
    }
    unsigned Press()
    {
        if (!script.empty())
        {
            const auto it = script.find(picture++);
            if (it != script.end()) held = it->second;
            return held;
        }
        if (!seed) return 0;
        if (left-- > 0) return held;
        const uint32_t r = Next();
        left = 2 + (int)(r % 24);
        held = 0;
        if (r >> 8 & 3) held |= 0x10u << (r >> 10 & 3);
        if (r >> 12 & 1) held |= GBA_PAD_A;
        if ((r >> 13 & 7) == 0) held |= GBA_PAD_B;
        if ((r >> 16 & 15) == 0) held |= GBA_PAD_START;
        if ((r >> 20 & 31) == 0) held |= GBA_PAD_SELECT;
        if ((r >> 25 & 7) == 0) held |= r >> 28 & 1 ? GBA_PAD_L : GBA_PAD_R;
        return held;
    }
};

struct CompareOptions
{
    const char *rom = nullptr, *library = nullptr, *save = nullptr, *missed = nullptr, *shots = nullptr, *pad = nullptr;
    long pictures = 3600, every = 600, plant = -1;
    uint32_t seed = 1;
    bool time = false;
};
int Compare(const CompareOptions& o)
{
    std::map<long, unsigned> script;
    if (o.pad)
    {
        std::ifstream f(o.pad);
        long at = 0;
        for (unsigned buttons = 0; f >> std::dec >> at >> std::hex >> buttons;) script[at] = buttons;
        if (script.empty())
        {
            std::printf("no buttons in %s\n", o.pad);
            return 2;
        }
    }
    const Bytes rom = Read(o.rom);
    const GbaGame* code = o.library ? CodeOf(o.library) : nullptr;
    if (!code)
    {
        std::printf("no compiled code: %s\n", o.library ? o.library : "--library is missing");
        return 2;
    }
    const char* why = nullptr;
    GbaConsole* a = gba_console_new(rom.data(), rom.size(), code, &why);
    if (!a || why)
    {
        std::printf("not compared: %s\n", why ? why : "?");
        return 2;
    }
    GbaConsole* b = gba_console_new(rom.data(), rom.size(), nullptr, &why);
    if (o.save)
    {
        const Bytes save = Read(o.save);
        gba_console_save_write(a, save.data(), save.size());
        gba_console_save_write(b, save.data(), save.size());
    }
    Hands hands{ o.seed };
    hands.script = script;
    const char* different = nullptr;
    uint64_t samples = 0, loud = 0, changed = 0, pressed = 0;
    unsigned last = 0;
    int loudest = 0;
    long n = 0;
    std::vector<uint32_t> before(GBA_WIDTH * GBA_HEIGHT);
    for (; n < o.pictures && !different; n++)
    {
        const unsigned pads = hands.Press();
        pressed += pads && pads != last;
        last = pads;
        gba_console_run(a, pads);
        gba_console_run(b, pads);
        if (n == o.plant)   // (its save memory or its picture: whatever comes first is noticed)
        {
            Bytes save(gba_console_save_size(a) + 256);
            save.resize(gba_console_save_read(a, save.data(), save.size()));
            save.resize(std::max<size_t>(save.size(), 1));
            save[0] ^= 1;
            gba_console_save_write(a, save.data(), save.size());
        }
        const int16_t *s = nullptr, *t = nullptr;
        const size_t ns = gba_console_sound(a, &s), nt = gba_console_sound(b, &t);
        if (std::memcmp(gba_console_picture(a), gba_console_picture(b), before.size() * 4)) different = "the picture";
        else if (ns != nt || std::memcmp(s, t, ns * 4) || gba_console_sound_rate(a) != gba_console_sound_rate(b)) different = "the sound";
        else if (gba_console_save_mark(a) != gba_console_save_mark(b)) different = "the save";
        else if (gba_console_state_sum(a) != gba_console_state_sum(b)) different = "the console's memory";
        samples += ns;
        for (size_t i = 0; i < ns * 2; i++) loud += std::abs(s[i]) > 200, loudest = std::max(loudest, std::abs((int)s[i]));
        changed += std::memcmp(before.data(), gba_console_picture(a), before.size() * 4) != 0;
        std::memcpy(before.data(), gba_console_picture(a), before.size() * 4);
        if (o.shots && (n % o.every == o.every - 1 || different))
            Shot(gba_console_picture(a), fs::path(o.shots) / (std::to_string(n + 1) + ".ppm"));
    }
    if (!different)
    {
        Bytes s(gba_console_save_size(a) + 256), t(gba_console_save_size(b) + 256);
        s.resize(gba_console_save_read(a, s.data(), s.size()));
        t.resize(gba_console_save_read(b, t.data(), t.size()));
        if (s != t) different = "the save at the end";
    }
    const RetroCounts c = gba_console_counts(a);
    const double all = (double)(c.compiled + c.missed_rom + c.missed_ram + c.events) + 1e-9;
    if (!different && !c.compiled) different = "nothing: no compiled code ran, which";
    std::printf("%s %s: %ld pictures (%.0f s of the console), %.1f million instructions; compiled %.2f %%, ROM not found %.2f %% (%u places), "
                "RAM %.2f %%, system %.2f %%; %llu pictures changed, %llu presses, %llu sound pairs, %llu loud, loudest %d, save %u bytes\n",
                different ? "FAIL" : "same", Utf8(fs::path(o.rom).filename()).c_str(), n, n / gba_console_rate(), all / 1e6,
                100 * c.compiled / all, 100 * c.missed_rom / all, retro_code_missed_count(gba_console_code(a)), 100 * c.missed_ram / all,
                100 * c.events / all, (unsigned long long)changed, (unsigned long long)pressed, (unsigned long long)samples,
                (unsigned long long)loud, loudest, (unsigned)gba_console_save_size(a));
    if (different) std::printf("  %s differs in picture %ld\n", different, n);
    if (o.missed) retro_code_write_missed(gba_console_code(a), o.missed);
    gba_console_free(a);
    gba_console_free(b);
    for (int side = 0; o.time && side < 2; side++)
    {
        GbaConsole* g = gba_console_new(rom.data(), rom.size(), side ? nullptr : code, &why);
        Hands again{ o.seed };
        again.script = script;
        const auto t0 = std::chrono::steady_clock::now();
        for (long i = 0; i < o.pictures; i++) gba_console_run(g, again.Press());
        std::printf("  %s: %.0f pictures a second\n", side ? "interpreted" : "compiled",
                    o.pictures / std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        gba_console_free(g);
    }
    return different ? 1 : 0;
}
}   // namespace

// A folder nobody else has, so that several copies of this test can run at once, with letters no single Windows code page has,
// as in a player's name. Empty: none could be made
fs::path OwnFolder()
{
    std::random_device random;
    for (int tries = 0; tries < 100; tries++)
    {
        const std::string number = std::to_string(random());
        const fs::path p = fs::temp_directory_path() / (std::u8string(u8"recomparch_gba_family_test_\u00E9\u0142\u30DD_") + std::u8string(number.begin(), number.end()));
        std::error_code ec;
        if (fs::create_directory(p, ec)) return p;   // (true: it wasn't there before)
    }
    return {};
}

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // (what failed is seen also when the program stops)
    CompareOptions o;
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        if (a == "--time") { o.time = true; continue; }
        const char* v = i + 1 < argc ? argv[++i] : "";
        if (a == "--compare") o.rom = v;
        else if (a == "--library") o.library = v;
        else if (a == "--save") o.save = v;
        else if (a == "--pad") o.pad = v;
        else if (a == "--missed") o.missed = v;
        else if (a == "--shots") o.shots = v;
        else if (a == "--pictures") o.pictures = std::atol(v);
        else if (a == "--every") o.every = std::max(1l, std::atol(v));
        else if (a == "--plant") o.plant = std::atol(v);
        else if (a == "--seed") o.seed = (uint32_t)std::strtoul(v, nullptr, 10);
        else
        {
            std::printf("unknown option %s\n", argv[i - 1]);
            return 2;
        }
    }
    if (o.rom) return Compare(o);
    const fs::path root = OwnFolder();
    if (root.empty())
    {
        std::printf("FAILED: no folder of its own can be made in %s\n", Utf8(fs::temp_directory_path()).c_str());
        return 1;
    }
    Console();
    KnownCartridge();
    for (const bool compiled : { true, false })
    {
        s_now = compiled ? "plain, compiled: " : "plain, interpreted: ";
        Fast(false);
        Basics(root, compiled);
        Fast(true);
        Saves(root, compiled);
    }
    OnlyLooked(root);
    CodeFiles(root);
    SystemCalls(root);
    BadFiles(root);
    std::error_code ec;
    fs::remove_all(root, ec);
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
