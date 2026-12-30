// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gb_family_test: the Game Boy family as the hub drives it, with a made-up hub: opening
// a game file, pictures and sound coming out, buttons and settings going in, saves and their
// backups, pause, reset and stop, the list of missed code, files that aren't games.
// Usage: recomparch_gb_family_test [--play <rom.gb> [--library <file>] [--pictures N] [--shot <file.ppm>]]
//   --play: runs one game file as fast as it goes and says what it did (for looking at a program)
#ifdef _WIN32
#include <io.h>   // (before SameBoy's stand-in for stdio.h, which declares access() anew)
#include <cstdio>
#undef fseek      // (it makes this a macro, which std::fseek can't be)
#endif
#include "platform/save_file.h"
#include "gameboy/gb_console.h"
#include "gameboy/gb_family.h"
#include "retro/retro_family.h"
#include "../test_harness/run_folder.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#ifdef __linux__
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

namespace
{
int s_checks = 0, s_failed = 0;
void Check(bool ok, const char* what)
{
    s_checks++;
    if (!ok) s_failed++, std::printf("FAILED: %s\n", what);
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
    std::string log;
} s_hub;

// Paths go through the table as UTF-8 (family.h)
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

void Write(const fs::path& p, const std::vector<uint8_t>& d)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write((const char*)d.data(), (std::streamsize)d.size());
}
std::vector<uint8_t> Read(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
}

// A small program of ours: shows the held buttons in the picture's scroll register and counts its
// starts in the cartridge's kept memory (which is FF everywhere when new: the first start makes 0).
// busy: it also changes that memory all the time.
std::vector<uint8_t> CounterGame(bool busy = false)
{
    std::vector<uint8_t> rom(0x8000, 0);
    static const uint8_t start[] = { 0x00, 0xC3, 0x50, 0x01 };
    std::memcpy(&rom[0x100], start, sizeof(start));
    rom[0x147] = 0x03;                                  // MBC1 + RAM + battery
    rom[0x149] = 0x02;                                  // 8 KB of it
    static const uint8_t code[] = {
        0xF3, 0x3E, 0x0A, 0xEA, 0x00, 0x00,             // cartridge memory on
        0x21, 0x00, 0xA0, 0x34,                         // count this start
        0x3E, 0x80, 0xE0, 0x26, 0x3E, 0x77, 0xE0, 0x24, // a steady tone
        0x3E, 0xFF, 0xE0, 0x25, 0x3E, 0xF0, 0xE0, 0x12, 0x3E, 0x00, 0xE0, 0x13, 0x3E, 0x87, 0xE0, 0x14,
        0x3E, 0x10, 0xE0, 0x00,                         // loop: read the buttons (A B Select Start)
        0xF0, 0x00, 0xF0, 0x00, 0xE6, 0x0F, 0xE0, 0x47, // held ones become the background's colours
        0xEA, 0x01, 0xA0,                               // and are kept in A001
        0x18, 0xEF,
    };
    std::memcpy(&rom[0x150], code, sizeof(code));
    static const uint8_t again[] = { 0x21, 0x02, 0xA0, 0x34, 0x18, 0xFA };   // count in A002 for ever
    if (busy) std::memcpy(&rom[0x150 + 10], again, sizeof(again));
    return rom;
}

// Turns the picture black if the cartridge's clock says 5 hours, else white and sets it to 5 hours. Nothing else is kept.
std::vector<uint8_t> ClockGame(uint8_t type)
{
    std::vector<uint8_t> rom = CounterGame();
    rom[0x147] = type;
    rom[0x149] = type == 0x10 ? 0x02 : 0x00;
    static const uint8_t code[] = {
        0xF3, 0x3E, 0x0A, 0xEA, 0x00, 0x00,             // cartridge memory and clock on
        0x3E, 0x0A, 0xEA, 0x00, 0x40,                   // the hours, as they stand now
        0xAF, 0xEA, 0x00, 0x60, 0x3C, 0xEA, 0x00, 0x60,
        0xFA, 0x00, 0xA0, 0xFE, 0x05,
        0x3E, 0x00, 0x20, 0x02, 0x3E, 0xFF,             // 5: black
        0xE0, 0x47,
        0xB7, 0x20, 0x05,                               // set them, if they weren't
        0x3E, 0x05, 0xEA, 0x00, 0xA0,
        0x18, 0xFE,
    };
    std::fill(rom.begin() + 0x150, rom.begin() + 0x200, 0);
    std::memcpy(&rom[0x150], code, sizeof(code));
    return rom;
}

struct Session
{
    RaGame* game = nullptr;
    std::thread thread;
    char error[512] = {};
    const RaFamily* family = Gb_Family(RA_FAMILY_ABI);

    bool Open(const fs::path& install, const std::string& library = "")
    {
        static std::string dir, lib;
        dir = Utf8(install);
        lib = library;
        RaGameInfo info{};
        info.struct_size = sizeof(info);
        info.game_id = "GB00000000";
        info.console = "gb";
        info.core = "core_gb";
        info.install_dir = dir.c_str();
        info.game_code_lib = lib.c_str();
        if (!family->probe(&s_host, &info)) return false;
        Close();   // (a session opened again: the game before goes first)
        game = family->open(&s_host, &info, error, sizeof(error));
        return game != nullptr;
    }
    void Start() { thread = std::thread([this] { family->start(game); }); }
    void Stop()
    {
        family->stop(game);
        if (thread.joinable()) thread.join();
    }
    // The game is freed as a host that runs several games in one process would (LeakSanitizer checks it)
    void Close()
    {
        if (game && thread.joinable()) Stop();
        RetroFamily_Close(game);
        game = nullptr;
    }
    ~Session() { Close(); }
};

// No waiting for real time (retro_family.cpp looks at this when it opens a game)
void Fast(bool on)
{
#ifdef _WIN32
    _putenv_s("RECOMP_RETRO_FAST", on ? "1" : "0");
#else
    setenv("RECOMP_RETRO_FAST", on ? "1" : "0", 1);
#endif
}
// a save write that fails on purpose at one step ("close", "rename", or "rename+back": the last rename and putting the old save
// back; "" for none): platform/save_file.h, and retro_family.cpp WriteFile() for a save without a backup
int s_notHeld = 0;   // renames of a save during which the program could have been ended (platform/save_gate.h)
void Fault(const char* step, bool backup = false)
{
    g_saveFileFailClose = backup && !std::strcmp(step, "close") ? +[](const fs::path&) { return true; } : nullptr;
    // ("rename+back": nor does a later try get there, which finds no save under its name and so nothing to move aside)
    g_saveFileFailRename = (backup && !std::strcmp(step, "rename")) || !std::strcmp(step, "rename+back") ? +[](const fs::path&, const fs::path& to) { s_notHeld += g_saveGate < 1; return to.extension() == ".sav"; } : nullptr;
#ifdef _WIN32
    _putenv_s("RECOMP_RETRO_SAVE_FAULT", step);
#else
    setenv("RECOMP_RETRO_SAVE_FAULT", step, 1);
#endif
}

uint64_t Pictures()
{
    std::lock_guard g(s_hub.lock);
    return s_hub.pictures;
}
bool WaitPictures(uint64_t more)
{
    const uint64_t want = Pictures() + more;
    for (int i = 0; i < 2000 && Pictures() < want; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return Pictures() >= want;
}

void Family()
{
    // (a folder with letters no single Windows code page has, as in a player's name)
    const fs::path root = NewRunFolder(u8"recomparch_gb_family_test_é_ñ_ポ");
    s_hub.game = root / "Counter";
    const fs::path install = s_hub.game / "game" / "GB00000000", save = s_hub.game / "saves" / "Counter.sav";
    Write(install / kRetroGameFile, CounterGame());

    const RaFamily* f = Gb_Family(RA_FAMILY_ABI);
    Check(f && !Gb_Family(RA_FAMILY_ABI + 1), "only this program's interface version");
    RaGameInfo other{};
    other.core = "core_gc_wii";
    Check(f && !f->probe(&s_host, &other), "another console's game isn't its own");

    s_hub.settings["gb.colours"] = "contrast";
    Session s;
    Check(s.Open(install), "opens a game file");
    Check(f->state(s.game) == RA_STATE_STARTING, "open doesn't run it");
    const auto t0 = std::chrono::steady_clock::now();
    s.Start();
    Check(WaitPictures(60), "pictures come");
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    Check(took > 0.8, "at the console's speed, not faster");
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.w == 160 && s_hub.h == 144 && s_hub.rate == 48000, "the picture's size and the sound's rate");
        Check(s_hub.sound > 40000 && s_hub.loud > 10000, "sound comes with them");
        Check(s_hub.last[0] == 0xFF000000u, "nothing held: every shade black");   // (palette register 0F: colour 0 = 3)
        s_hub.pad.connected = 1;
        s_hub.pad.buttons = 0x1000 | 0x4000 | 0x0010 | 0x0020;   // A, B, Start, Select
    }
    WaitPictures(5);
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.last[0] == 0xFFFFFFFFu, "all four buttons held reach the game");
        s_hub.settings["gb.colours"] = "night";
    }
    f->apply_settings(s.game);
    WaitPictures(5);
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.last[0] == 0xFFDCEBFAu, "a new colour set while playing");
    }
    f->pause(s.game, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    const uint64_t held = Pictures();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    Check(Pictures() == held && f->state(s.game) == RA_STATE_PAUSED, "pause holds it");
    f->pause(s.game, 0);
    Check(WaitPictures(3), "and lets it go on");
    Check(Read(save).size() >= 0x2000 && Read(save)[0] == 0, "the save is written while playing, once it is quiet");
    f->reset(s.game);
    WaitPictures(5);
    s.Stop();
    Check(Read(save)[0] == 1, "reset starts the program again and keeps the cartridge's memory");
    const std::vector<uint8_t> missed = Read(s_hub.game / kRetroMissedFile);
    Check(std::string(missed.begin(), missed.end()).find("sm83 rom 100 0") != std::string::npos, "code that wasn't compiled is noted");
    Check(!fs::exists(s_hub.game / "save_backups"), "no backup of a save there wasn't");

    Session again;
    Check(again.Open(install), "opens again");
    again.Start();
    WaitPictures(40);
    again.Stop();
    Check(Read(save)[0] == 2, "the save is loaded");
    size_t backups = 0;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(s_hub.game / "save_backups", ec)) backups += Read(e.path())[0] == 1;
    Check(backups == 1, "the save before this session is backed up, once");

    // stopped while paused, before a picture, and twice
    Session quick;
    quick.Open(install);
    quick.Start();
    f->pause(quick.game, 1);
    quick.Stop();
    quick.family->stop(quick.game);
    Check(Read(save)[0] >= 2, "stop while paused");

    // a save that is there but can't be read (here: a folder of that name) isn't written over
    s_hub.game = root / "Held";
    Write(s_hub.game / "game" / kRetroGameFile, CounterGame());
    Write(s_hub.game / "saves" / "Held.sav" / "inside", { 1, 2, 3 });
    s_hub.log.clear();
    Session held2;
    Check(held2.Open(s_hub.game / "game"), "a game opens although its save can't be read");
    held2.Start();
    WaitPictures(40);
    held2.Stop();
    Check(s_hub.log.find("can't be read") != std::string::npos, "and that is said");
    Check(Read(s_hub.game / "saves" / "Held.sav" / "inside").size() == 3 && !fs::exists(s_hub.game / "saves" / "Held.sav.new"),
          "the save is left as it is");

    // a cartridge's clock is part of its save, also when the game changes nothing else, and when there is nothing else
    // (type 0F has no memory)
    s_hub.settings["gb.colours"] = "contrast";
    for (uint8_t type : { 0x0F, 0x10 })
    {
        s_hub.game = root / (type == 0x0F ? "Clock" : "ClockAndMemory");
        const fs::path clock = s_hub.game / "saves" / (std::string(type == 0x0F ? "Clock" : "ClockAndMemory") + ".sav");
        Write(s_hub.game / "game" / kRetroGameFile, ClockGame(type));
        for (int start = 0; start < 2; start++)
        {
            Session c;
            Check(c.Open(s_hub.game / "game"), "a cartridge with a clock opens");
            c.Start();
            WaitPictures(start ? 5 : 45);
            f->pause(c.game, 1);
            if (!start) Check(fs::exists(clock), "setting only the clock is saved, once the game is quiet");
            // (the picture is white while the clock isn't set, black once the program finds its own hour in it)
            uint32_t shown = 0;
            {
                std::lock_guard g(s_hub.lock);
                shown = s_hub.last[0];
            }
            Check(shown == (start ? 0xFF000000u : 0xFFFFFFFFu), start ? "the clock is still set at the next start" : "a new clock isn't set");
            c.Stop();
        }
        const auto written = fs::last_write_time(clock);
        Session idle;
        idle.Open(s_hub.game / "game");
        idle.Start();
        WaitPictures(40);
        idle.Stop();
        Check(fs::last_write_time(clock) == written, "a clock that only goes on isn't a change");
    }

    // HALT is the interpreter's on purpose: it is never noted as missing, what follows it is
    s_hub.game = root / "Halt";
    {
        std::vector<uint8_t> rom = CounterGame();
        static const uint8_t halts[] = { 0xF3, 0xAF, 0xE0, 0x0F, 0x00, 0x3C, 0xE0, 0xFF, 0x00, 0x76, 0x76, 0x00, 0x18, 0xFB };
        std::memcpy(&rom[0x150], halts, sizeof(halts));
        Write(s_hub.game / "game" / kRetroGameFile, rom);
        Session h;
        h.Open(s_hub.game / "game");
        h.Start();
        WaitPictures(4);
        h.Stop();
        const std::vector<uint8_t> list = Read(s_hub.game / kRetroMissedFile);
        const std::string noted(list.begin(), list.end());
        Check(noted.find("sm83 rom 15a ") == std::string::npos && noted.find("sm83 rom 15") != std::string::npos,
              "HALT isn't noted as missing, the code behind it is");
    }

    // backups: one a session, the five newest stay; when none can be made, the old save itself is kept
    s_hub.game = root / "Often";
    Write(s_hub.game / "game" / kRetroGameFile, CounterGame());
    const fs::path often = s_hub.game / "saves" / "Often.sav", kept = s_hub.game / "save_backups";
    for (int i = 0; i < 7; i++)     // (older ones, by their names)
        Write(kept / ("Often_2020010" + std::to_string(i + 1) + "_000000.sav"), { (uint8_t)(100 + i) });
    Write(often, std::vector<uint8_t>(0x2000, 7));
    const auto play = [&] {
        Session o;
        o.Open(s_hub.game / "game");
        o.Start();
        WaitPictures(40);
        f->reset(o.game);
        WaitPictures(40);
        o.Stop();
    };
    play();
    std::vector<int> firsts;
    for (const auto& e : fs::directory_iterator(kept)) firsts.push_back(Read(e.path())[0]);
    std::sort(firsts.begin(), firsts.end());
    Check(firsts == std::vector<int>({ 7, 103, 104, 105, 106 }), "one backup of the session, and the oldest ones went");
    Check(Read(often)[0] == 9, "the save went on from the old one");
    fs::remove_all(kept);
    Write(kept, { 1 });             // (a file where the backups' folder should be)
    s_hub.log.clear();
    play();
    int beside = 0;
    for (const auto& e : fs::directory_iterator(often.parent_path()))
        if (e.path() != often) beside += Read(e.path())[0] == 9;
    Check(beside == 1 && Read(often)[0] == 11, "without a backup the old save is kept beside the new one, once");
    Check(s_hub.log.find("No backup") != std::string::npos, "and that is said");
    // ...and the program ended just between moving the old save away and putting the new one in its place
    fs::remove_all(kept);
    const auto beside_it = [&](const char* more) { fs::path p = often; return p += more; };
    fs::rename(often, beside_it(".before_20990101_000000"));
    Write(beside_it(".before_20990101_000000.new"), { 77 });
    s_hub.log.clear();
    play();
    Check(Read(often)[0] == 13 && s_hub.log.find("was cut off") != std::string::npos, "a write cut off between its two steps: the old save goes on");
    Check(!fs::exists(beside_it(".before_20990101_000000")) && !fs::exists(beside_it(".before_20990101_000000.new")), "and nothing of it is left");
    const auto news = [&] {   // the .new files beside the save
        int n = 0;
        for (const auto& e : fs::directory_iterator(often.parent_path())) n += e.path().extension() == ".new";
        return n;
    };
    // a write that fails (a full disk: the close fails, or the last rename) leaves the save as it was and no .new behind; with and
    // without a backup (without one, the old save is moved aside first and must come back)
    for (const bool backup : { true, false })
        for (const char* step : { "close", "rename" })
        {
            fs::remove_all(kept);
            if (!backup) Write(kept, { 1 });   // (a file where the backups' folder should be)
            const std::vector<uint8_t> before = Read(often);
            int files = 0;
            for (const auto& e : fs::directory_iterator(often.parent_path())) files++, (void)e;
            Fault(step, backup);
            s_hub.log.clear();
            play();
            Fault("");
            // (the rename that fails means that another program has the save open: then the new one stays beside it, for the next start)
            int blocked = 0;
            std::vector<fs::path> beside_now;
            for (const auto& e : fs::directory_iterator(often.parent_path())) beside_now.push_back(e.path());
            for (const fs::path& p : beside_now)
                if (Utf8(p.filename()).find(".unsaved-") != std::string::npos) blocked += Read(p)[0] == before[0] + 2, fs::remove(p);
            Check(blocked == (backup && !std::strcmp(step, "rename")), "a save that another program blocks is kept beside the old one");
            int now = 0;
            for (const auto& e : fs::directory_iterator(often.parent_path())) now++, (void)e;
            Check(Read(often) == before && news() == 0 && now == files,
                  std::strcmp(step, "close") ? "a failed last rename: the save as it was, nothing new beside it"
                                             : "a failed close: the save as it was, nothing new beside it");
            Check(s_hub.log.find("couldn't be written") != std::string::npos, "and that is said");
        }
    const std::vector<fs::path> keptBefore = [&] {   // old saves kept on purpose by the tests above: not counted below
        std::vector<fs::path> o;
        for (const auto& e : fs::directory_iterator(often.parent_path())) o.push_back(e.path());
        return o;
    }();
    const auto olds = [&] {   // the old saves kept beside the save (<save>.before_<time>, not their .new) since then
        std::vector<fs::path> o;
        for (const auto& e : fs::directory_iterator(often.parent_path()))
            if (Utf8(e.path().filename()).find(".before_") != std::string::npos && e.path().extension() != ".new" &&
                std::find(keptBefore.begin(), keptBefore.end(), e.path()) == keptBefore.end())
                o.push_back(e.path());
        return o;
    };
    // the last rename fails and so does moving the old save back (no backup, so the old save had been moved aside): there is no save
    // under its name, so the pair stays whole, and the next start puts the old save back, instead of reading it as a deleted save
    {
        fs::remove_all(kept);
        Write(kept, { 1 });   // (a file where the backups' folder should be)
        const std::vector<uint8_t> before = Read(often);
        Fault("rename+back");
        s_hub.log.clear();
        s_notHeld = 0;
        play();
        Check(s_notHeld == 0, "the program can't be ended between the old save's new name and the new save's");
        Fault("");
        const std::vector<fs::path> o = olds();
        fs::path pair = o.empty() ? fs::path() : o[0];
        pair += ".new";
        Check(!fs::exists(often) && o.size() == 1 && Read(o[0]) == before && news() == 1 && fs::exists(pair),
              "old save not put back: it and the new one stay as a pair, nothing else");
        Check(s_hub.log.find("couldn't be put back") != std::string::npos, "and that is said");
        fs::remove_all(kept);
        s_hub.log.clear();
        play();
        Check(Read(often)[0] == before[0] + 2 && s_hub.log.find("was cut off") != std::string::npos && news() == 0 && olds().empty(),
              "the next start puts the old save back and goes on from it");
        int aside = 0;
        std::vector<fs::path> all;
        for (const auto& e : fs::directory_iterator(often.parent_path())) all.push_back(e.path());
        for (const fs::path& p : all)
            if (Utf8(p.filename()).find(".not-used-") != std::string::npos) aside += Read(p)[0] == before[0] + 2, fs::remove(p);
        Check(aside == 1, "and what couldn't be written stays under another name");
    }
    // a cut-off pair whose name is older than an old save kept on purpose (the clock was put back between them): the pair still
    // counts, the kept one stays as it is
    {
        fs::remove_all(kept);
        const std::vector<uint8_t> before = Read(often);
        fs::rename(often, beside_it(".before_20990101_000000"));
        Write(beside_it(".before_20990101_000000.new"), { 80 });
        Write(beside_it(".before_20990101_000002"), { 81 });   // (kept on purpose, later by name)
        s_hub.log.clear();
        play();
        Check(Read(often)[0] == before[0] + 2 && s_hub.log.find("was cut off") != std::string::npos,
              "a cut-off pair older by name than a kept old save: the old save of the pair comes back");
        Check(news() == 0 && !fs::exists(beside_it(".before_20990101_000000")) && Read(beside_it(".before_20990101_000002")) == std::vector<uint8_t>{ 81 },
              "and the kept old save stays as it was");
        fs::remove(beside_it(".before_20990101_000002"));
    }
    // (rev-gb9's M5) the save is there, and a stray pair lies beside it: nothing is put back over the save, the pair's .new goes,
    // its old save stays (kept on purpose, as far as anyone can tell)
    {
        fs::remove_all(kept);
        const std::vector<uint8_t> before = Read(often);
        Write(beside_it(".before_20990101_000007"), { 90 });
        Write(beside_it(".before_20990101_000007.new"), { 91 });
        s_hub.log.clear();
        play();
        Check(Read(often)[0] == before[0] + 2 && s_hub.log.find("was cut off") == std::string::npos && news() == 0 &&
                  Read(beside_it(".before_20990101_000007")) == std::vector<uint8_t>{ 90 },
              "a save there and a stray pair beside it: the save goes on, nothing put back over it");
        fs::remove(beside_it(".before_20990101_000007"));
    }
    // (rev-gb9's M4) two cut-off pairs, no save: the newer pair's old save comes back, the older pair's .new goes
    {
        fs::remove_all(kept);
        const std::vector<uint8_t> before = Read(often);
        fs::rename(often, beside_it(".before_20990101_000004"));
        Write(beside_it(".before_20990101_000004.new"), { 70 });
        Write(beside_it(".before_20990101_000001"), { 60 });
        Write(beside_it(".before_20990101_000001.new"), { 61 });
        s_hub.log.clear();
        play();
        Check(Read(often)[0] == before[0] + 2 && news() == 0 && !fs::exists(beside_it(".before_20990101_000004")) &&
                  Read(beside_it(".before_20990101_000001")) == std::vector<uint8_t>{ 60 },
              "two cut-off pairs: the newer one's old save comes back, the older old save stays");
        fs::remove(beside_it(".before_20990101_000001"));
    }
    fs::remove_all(kept);
    // no save, and no half-done write: a new game, whatever older files lie there. Also a .new that a crash left beside an old
    // save that was kept on purpose: it isn't that old save's own, so the save the player took away stays away, and it is removed
    fs::rename(often, beside_it(".before_20990101_000001"));
    Write(beside_it(".new"), { 78 });
    Write(beside_it(".before_20990101_000000.new"), { 79 });   // (an older old save's .new, whose old save is gone)
    play();
    Check(Read(often)[0] < 13, "a save the player took away stays away");
    Check(!fs::exists(beside_it(".new")) && !fs::exists(beside_it(".before_20990101_000000.new")) && fs::exists(beside_it(".before_20990101_000001")),
          "the stray .new files are removed, the old save kept on purpose stays");

    // a game that never leaves its kept memory alone is saved while it runs all the same
    s_hub.game = root / "Busy";
    Write(s_hub.game / "game" / kRetroGameFile, CounterGame(true));
    Fast(true);
    Session busy;
    Check(busy.Open(s_hub.game / "game"), "a game that writes its save all the time opens");
    busy.Start();
    WaitPictures(1240);   // (20 seconds of its time)
    f->pause(busy.game, 1);
    Check(Read(s_hub.game / "saves" / "Busy.sav").size() >= 0x2000, "its save is written although it never gets quiet");
    busy.Stop();
    Fast(false);

#ifdef __linux__
    // a code library cut short: said, and played without it (dlopen would end the program at its first touch of what is missing)
    Dl_info c_library{};
    Check(dladdr((void*)&std::strtol, &c_library) && c_library.dli_fname, "a library to cut");
    std::vector<uint8_t> cut = Read(c_library.dli_fname);
    const size_t whole = cut.size();
    for (const size_t left : { whole - 1, whole / 2, (size_t)9000, (size_t)100, (size_t)10 })
    {
        cut.resize(left);
        Write(root / "cut.so", cut);
        s_hub.log.clear();
        Session half;
        Check(half.Open(s_hub.game / "game", Utf8(root / "cut.so")), "a game whose code library is cut short opens");
        half.Start();
        WaitPictures(3);
        half.Stop();
        Check(s_hub.log.find("can't be loaded") != std::string::npos, "and it is said that the library can't be loaded");
    }
    // the same without a list of sections (stripped that far, e_shoff and e_shnum 0): only the program headers tell what is missing
    cut = Read(c_library.dli_fname);
    std::fill(cut.begin() + 0x28, cut.begin() + 0x30, 0);   // e_shoff
    cut[0x3C] = cut[0x3D] = 0;                               // e_shnum
    cut.resize(whole / 2);
    Write(root / "cut.so", cut);
    s_hub.log.clear();
    {
        Session half;
        Check(half.Open(s_hub.game / "game", Utf8(root / "cut.so")), "a game whose code library has no sections and is cut short opens");
        half.Start();
        WaitPictures(3);
        half.Stop();
    }
    Check(s_hub.log.find("can't be loaded") != std::string::npos, "and that library isn't loaded either");
#endif

    // files that aren't games
    Session bad;
    Write(root / "Bad" / kRetroGameFile, std::vector<uint8_t>(20, 7));
    Check(!bad.Open(root / "Bad") && std::strstr(bad.error, "too small"), "a file too small to be a game");
    Check(!bad.Open(root / "None") && std::strstr(bad.error, "can't be read"), "no file at all");
    Write(root / "Odd" / kRetroGameFile, std::vector<uint8_t>(0x4321, 0xFF));
    Session odd;
    Check(odd.Open(root / "Odd"), "a file of an odd size full of nothing opens");
    odd.Start();
    WaitPictures(3);
    odd.Stop();
    fs::remove_all(root);
}

// Our start-up program, for every console and kind of game
void StartProgram()
{
    for (GbModel m : { GB_CONSOLE_DMG, GB_CONSOLE_POCKET, GB_CONSOLE_COLOR })
        for (int flag : { 0x00, 0x80, 0xC0 })
        {
            std::vector<uint8_t> program(0x900), rom(0x8000);
            Check(gb_start_program(program.data(), m, (uint8_t)flag) <= 0xFE, "the start-up program fits");
            rom[0x100] = 0x18;   // jr to itself
            rom[0x101] = 0xFE;
            rom[0x143] = (uint8_t)flag;
            const char* why = nullptr;
            GbConsole* g = gb_console_new(rom.data(), rom.size(), nullptr, m, &why);
            Check(g && gb_console_peek(g, 0x100) == 0x18 && gb_console_peek(g, 0) == 0, "it ends and the cartridge shows");
            Check(gb_console_peek(g, 0xFF40) == 0x91 && gb_console_peek(g, 0xFF44) == 0 && gb_console_peek(g, 0xFF26) == 0xF1,
                  "the picture is on, in its last line, and the first sound channel too");
            const int16_t* s = nullptr;
            gb_console_run(g, 0);
            const size_t n = gb_console_sound(g, &s);
            int loudest = 0;
            for (size_t i = 0; i < n * 2; i++) loudest = std::max(loudest, std::abs(s[i]));
            Check(loudest < 200, "and it is silent");
            gb_console_free(g);
        }
}

// A blank header twice isn't a multi-game cartridge (gb_console.c)
void BlankHeader()
{
    std::vector<uint8_t> rom(0x80000, 0xFF);
    static const uint8_t code[] = {
        0x00, 0xC3, 0x50, 0x01,
    };
    static const uint8_t body[] = {
        0x3E, 0x01, 0xEA, 0x00, 0x40, 0x3E, 0x02, 0xEA, 0x00, 0x20,   // bank 34 (hex 22)
        0xFA, 0x00, 0x40, 0xE0, 0x80, 0x18, 0xFE,
    };
    std::memcpy(&rom[0x100], code, sizeof(code));
    std::memcpy(&rom[0x150], body, sizeof(body));
    rom[0x147] = 0x01;
    rom[0x148] = 0x04;
    rom[0x149] = 0x00;
    for (int b = 0; b < 32; b++)
        if (b) rom[(size_t)b * 0x4000] = (uint8_t)b;
    const char* why = nullptr;
    GbConsole* g = gb_console_new(rom.data(), rom.size(), nullptr, GB_CONSOLE_DMG, &why);
    Check(g != nullptr, "a big home-made cartridge");
    for (int i = 0; i < 3; i++) gb_console_run(g, 0);
    Check(gb_console_peek(g, 0xFF80) == 2, "its banks are those of an ordinary cartridge (34 of 32 is bank 2)");
    gb_console_free(g);
}

int Play(const char* file, const char* library, int pictures, const char* shot)
{
    const fs::path dir = NewRunFolder("recomparch_gb_play");
    s_hub.game = dir;
    Write(dir / kRetroGameFile, Read(file));
    Fast(true);
    Session s;
    if (!s.Open(dir, library)) { std::printf("%s\n", s.error); return 1; }
    s.Start();
    while ((int)Pictures() < pictures) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    s.Stop();
    std::printf("%s%llu pictures, %u sound pairs, %llu of them loud\n", s_hub.log.c_str(), (unsigned long long)s_hub.pictures,
                (unsigned)s_hub.sound, (unsigned long long)s_hub.loud);
    if (shot)
    {
        std::ofstream f(shot, std::ios::binary);
        f << "P6 " << s_hub.w << " " << s_hub.h << " 255\n";
        for (uint32_t p : s_hub.last) f << (char)(p >> 16) << (char)(p >> 8) << (char)p;
    }
    fs::remove_all(dir);
    return 0;
}
}   // namespace

int main(int argc, char** argv)
{
    const char *play = nullptr, *library = "", *shot = nullptr;
    int pictures = 600;
    for (int i = 1; i + 1 < argc; i += 2)
    {
        if (!std::strcmp(argv[i], "--play")) play = argv[i + 1];
        else if (!std::strcmp(argv[i], "--library")) library = argv[i + 1];
        else if (!std::strcmp(argv[i], "--pictures")) pictures = std::atoi(argv[i + 1]);
        else if (!std::strcmp(argv[i], "--shot")) shot = argv[i + 1];
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // (what failed is seen also when the program stops)
    if (play) return Play(play, library, pictures, shot);
    StartProgram();
    Family();
    BlankHeader();
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
