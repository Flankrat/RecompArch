// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_snes_family_test: the SNES family as the hub drives it, with a made-up hub: opening a game file, pictures and
// sound coming out at the console's rate, both pads and settings going in, the battery's memory in the save file, pause, reset,
// the list of missed code, a library of compiled code against the interpreter, libraries that don't fit, a Super FX cartridge, a
// lost sound program, files that aren't games, an NES in the same program; on Linux also a full disk and a program that is
// ended while it saves. The programs are ours (make_family.py). What the kit does for every console (backups, saves that
// can't be read) is tested with the Game Boy's.
// Usage: recomparch_snes_family_test [--play <game.sfc> [--library <file>] [--pictures N] [--mash]]
//   --play: runs one game file as fast as it goes and prints check numbers of what came out. --mash: buttons held in turn
#include <cstdint>
// (two games of one name)
#define family_game nes_game
#define family_game_busy nes_game_busy
#include "nes_family_game.inc"
#undef family_game
#undef family_game_busy
#include "snes_family_game.inc"
#include "retro/retro_family.h"
#include "retro_mesen/nes_family.h"
#include "retro_mesen/snes_family.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifdef __linux__
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
typedef std::vector<uint8_t> Bytes;

namespace
{
int s_checks = 0, s_failed = 0;
void Check(bool ok, const char* what)
{
    s_checks++;
    if (!ok) s_failed++, std::printf("FAILED: %s\n", what);
}

struct Hub
{
    std::mutex lock;
    fs::path game;
    std::map<std::string, std::string> settings;
    RaPad pad[2] = {};
    bool mash = false;
    uint64_t pictures = 0, sound = 0, loud = 0, sum = 7;
    uint32_t rate = 0, w = 0, h = 0, point = 0, top = 0, bottom = 0;
    float aspect = 0;
    std::string log, notices;
} s_hub;

std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return { u.begin(), u.end() };
}
void Sum(const void* p, size_t n)
{
    for (const uint8_t *b = (const uint8_t*)p, *e = b + n; b < e; b++) s_hub.sum = (s_hub.sum ^ *b) * 0x100000001B3ull;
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
    s_hub.w = f->width, s_hub.h = f->height, s_hub.aspect = f->aspect;
    s_hub.top = *(const uint32_t*)f->pixels;
    s_hub.bottom = *(const uint32_t*)((const char*)f->pixels + (size_t)(f->height - 1) * f->pitch);
    s_hub.point = *(const uint32_t*)((const char*)f->pixels + 100 * f->pitch + 400);
    for (uint32_t y = 0; y < f->height; y++) Sum((const char*)f->pixels + (size_t)y * f->pitch, f->width * 4u);
    return RA_OK;
}
int Audio(const RaHost*, const RaAudioBlock* b)
{
    std::lock_guard g(s_hub.lock);
    s_hub.sound += b->frames;
    s_hub.rate = b->rate;
    for (uint32_t i = 0; i < b->frames * b->channels; i++) s_hub.loud += std::abs(((const int16_t*)b->samples)[i]) > 200;
    Sum(b->samples, b->frames * b->channels * 2u);
    return RA_OK;
}
int Pad(const RaHost*, uint32_t port, RaPad* out)
{
    std::lock_guard g(s_hub.lock);
    if (port > 1) return RA_ERR_ARGS;
    *out = s_hub.pad[port];
    if (s_hub.mash && port == 0)   // each button for 8 pictures, then 8 without; Start seldom
    {
        static const uint16_t turn[8] = { 0x1000, 0x0008, 0x2000, 0x0002, 0x8000, 0x0004, 0x0200, 0x0001 };
        const uint64_t n = s_hub.pictures;
        out->connected = 1;
        out->buttons = n % 16 < 8 ? n / 16 % 20 == 1 ? 0x0010 : turn[n / 16 % 8] : 0;
    }
    return RA_OK;
}
int Rumble(const RaHost*, uint32_t, uint16_t, uint16_t) { return RA_OK; }
void Log(const RaHost*, RaLogLevel, const char*, const char* text)
{
    std::lock_guard g(s_hub.lock);
    s_hub.log += std::string(text) + "\n";
}
void Notice(const RaHost*, RaNoticeKind, const char*, const char* text)
{
    std::lock_guard g(s_hub.lock);
    s_hub.notices += std::string(text) + "\n";
}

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
// A new folder for this run alone: other copies of this test may be running
fs::path OwnFolder(const std::u8string& name)
{
    std::random_device random;
    std::error_code ec;
    for (int i = 0; i < 100; i++)
    {
        const fs::path p = fs::temp_directory_path() / (name + fs::path(std::to_string(random())).u8string());
        if (fs::create_directory(p, ec)) return p;
    }
    std::printf("no folder of its own in %s: %s\n", Utf8(fs::temp_directory_path()).c_str(), ec.message().c_str());
    std::exit(1);
}
Bytes Game() { return Bytes(family_game, family_game + sizeof family_game); }

struct Session
{
    explicit Session(const char* which = "snes") : console(which), family(console == "snes" ? Snes_Family(RA_FAMILY_ABI) : Nes_Family(RA_FAMILY_ABI)) {}
    ~Session()
    {
        if (thread.joinable()) Stop();
        RetroFamily_Close(game);
    }
    std::string console;
    const RaFamily* family;
    RaGame* game = nullptr;
    std::thread thread;
    char error[512] = {};

    bool Open(const fs::path& install, const std::string& library = "")
    {
        const std::string dir = Utf8(install), core = "core_" + console;
        RaGameInfo info{};
        info.struct_size = sizeof(info);
        info.game_id = "SNES00000000";
        info.console = console.c_str();
        info.core = core.c_str();
        info.install_dir = dir.c_str();
        info.game_code_lib = library.c_str();
        if (!family->probe(&s_host, &info)) return false;
        game = family->open(&s_host, &info, error, sizeof(error));
        return game != nullptr;
    }
    void Start() { thread = std::thread([this] { family->start(game); }); }
    void Stop()
    {
        family->stop(game);
        if (thread.joinable()) thread.join();
    }
};

void Environment(const char* name, const char* value) // (retro_family.cpp looks at these when it opens a game)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1);
    else unsetenv(name);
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
    // (5 minutes: only against a hang)
    for (int i = 0; i < 60000 && Pictures() < want; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return Pictures() >= want;
}
int First(const fs::path& p) // -1: no such file, or an empty one
{
    const Bytes b = Read(p);
    return b.empty() ? -1 : b[0];
}
bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

void Family(const fs::path& root)
{
    s_hub.game = root / "Counter";
    const fs::path install = s_hub.game / "game", save = s_hub.game / "saves" / "Counter.sav";
    Write(install / kRetroGameFile, Game());
    const RaFamily* f = Snes_Family(RA_FAMILY_ABI);
    Check(f && !Snes_Family(RA_FAMILY_ABI + 1), "only this program's interface version");
    Check(f && !std::strcmp(f->id, "snes") && f->setting_count == 2, "its name and its settings");

    Session s;
    Check(s.Open(install), "opens a game file");
    s.Start();
    Check(WaitPictures(90), "pictures come");
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.w == 256 && s_hub.h == 224 && s_hub.rate == 32000, "the picture's size, its edges hidden, and the sound's rate");
        Check(s_hub.aspect > 1.30f && s_hub.aspect < 1.31f, "a television's shape");
        Check(s_hub.point == 0xFF000000u, "no button: black");
        Check(s_hub.sound > 40000 && s_hub.loud > 10000, "sound comes with them");
        s_hub.pad[0].connected = s_hub.pad[1].connected = 1;
        s_hub.pad[0].buttons = 0x1000 | 0x0010 | 0x0008; // A, Start, right
        s_hub.pad[1].buttons = 0x4000 | 0x8000 | 0x2000 | 0x0100 | 0x0020 | 0x0004 | 0x0008; // X, Y, B, left shoulder, Back, left and right at once
        s_hub.pad[1].rt = 255;
        s_hub.pad[1].ly = 30000;
    }
    WaitPictures(5);
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.h == 224 && s_hub.top == s_hub.point && s_hub.bottom == s_hub.point && s_hub.point != 0xFF000000u, "with the edges hidden the 224 lines are all of the game's");
        s_hub.settings["snes.edges"] = "1";
    }
    f->apply_settings(s.game);
    WaitPictures(45);
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.h == 239 && s_hub.aspect > 1.22f && s_hub.aspect < 1.23f, "the edges shown, while playing");
        Check(s_hub.point == 0xFF004221u, "the picture shows the held buttons (B, Start, right: 9100) as its colour, 15 bits made 24");
        Check(s_hub.top == 0xFF000000u && s_hub.bottom == 0xFF000000u, "and above and below the 224 lines the console draws it is black");
    }
    const Bytes kept = Read(save);
    Check(kept.size() == 0x2000 && kept[0] == 0x00, "the battery's memory is written once it is quiet: 8 KB, FF + 1 at the first start");
    Check(kept.size() > 4 && kept[1] == 0x00 && kept[2] == 0x91 && kept[3] == 0xF0 && kept[4] == 0x68,
          "both pads reach the game: B Start right; A X L R, Y Select up, and never left with right");
    Check(kept.size() > 0x1234 && kept[0x1234] == 0x5A, "as the game wrote it");

    f->pause(s.game, 1);
    const uint64_t still = Pictures();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    Check(Pictures() <= still + 1 && f->state(s.game) == RA_STATE_PAUSED, "paused: no picture comes, but for one that had begun");
    f->pause(s.game, 0);
    Check(WaitPictures(3), "and goes on");

    f->reset(s.game);
    WaitPictures(40);
    s.Stop();
    const Bytes after = Read(save);
    Check(after.size() == 0x2000 && after[0] == 1 && after[0x1234] == 0x5A, "reset starts the program again and keeps the cartridge's memory");
    Check(kept.size() == 0x2000 && after.size() == 0x2000 && after[6] == (uint8_t)(kept[6] + 1), "and the console's own memory");
    Check(kept.size() == 0x2000 && after.size() == 0x2000 && after[7] == (uint8_t)(kept[7] + 1), "both its halves of 64 KB");
    const Bytes list = Read(s_hub.game / kRetroMissedFile);
    Check(Has(std::string(list.begin(), list.end()), "w65816 rom 8800 2\n"), "code that wasn't compiled is noted with its register widths: the interrupt's");
    Check(Has(s_hub.notices, "Playing without its compiled code: the game's code isn't built."), "the player hears that there is no compiled code");
    Session again;
    Check(again.Open(install), "opens again");
    again.Start();
    WaitPictures(20);
    again.Stop();
    Check(First(save) == 2, "the save is loaded");
    const Bytes on = Read(save);
    Check(on.size() == 0x2000 && on[6] == kept[6], "switched on again the console's own memory is new");

    // a save file much longer than the cartridge's memory: what fits is loaded, and it is written back at its right length
    s_hub.game = root / "Long";
    const fs::path lengthy = s_hub.game / "saves" / "Long.sav";
    Write(s_hub.game / "game" / kRetroGameFile, Game());
    Write(lengthy, Bytes(0x1000000, 0x33));
    Session longer;
    Check(longer.Open(s_hub.game / "game"), "opens with a save file of 16 MB");
    longer.Start();
    WaitPictures(20);
    longer.Stop();
    const Bytes fits = Read(lengthy);
    Check(fits.size() == 0x2000 && fits[0] == 0x34 && fits[0x1FFF] == 0x33, "loads the 8 KB that fit and writes 8 KB");

    // no battery: nothing is kept
    Bytes plain = Game();
    plain[0x7FD6] = 1;
    s_hub.game = root / "Plain";
    Write(s_hub.game / "game" / kRetroGameFile, plain);
    Session without;
    Check(without.Open(s_hub.game / "game"), "a cartridge with RAM and no battery");
    without.Start();
    WaitPictures(50);
    without.Stop();
    Check(!fs::exists(s_hub.game / "saves" / "Plain.sav"), "has no save file");

    // files that aren't games
    Session bad;
    Write(root / "Bad" / kRetroGameFile, Bytes(0x8000, 7));
    Check(!bad.Open(root / "Bad") && Has(bad.error, "Super Nintendo game"), "a file that isn't one");
    Write(root / "Short" / kRetroGameFile, Bytes(1, 7));
    Check(!bad.Open(root / "Short") && Has(bad.error, "Super Nintendo game"), "one byte");
    Bytes chip = Game();
    chip[0x7FD6] = 0x03; // a DSP
    Write(root / "Chip" / kRetroGameFile, chip);
    Check(!bad.Open(root / "Chip") && Has(bad.error, "extra chip"), "a chip it doesn't know");
    Check(!bad.Open(root / "None") && Has(bad.error, "can't be read"), "no file at all");
}

struct Result
{
    uint64_t pictures, sound, sum;
    std::string log, notices, status;
    Bytes save;
};
// So many pictures of a game file, as fast as they come, from an empty save
Result Fast(const fs::path& root, const Bytes& file, const char* library, int pictures)
{
    s_hub.game = root / "Fast";
    fs::remove_all(s_hub.game);
    Write(s_hub.game / "game" / kRetroGameFile, file);
    s_hub.pictures = s_hub.sound = s_hub.loud = 0, s_hub.sum = 7;
    s_hub.log.clear(), s_hub.notices.clear();
    Environment("RECOMP_RETRO_FAST", "1");
    Environment("RECOMP_RETRO_PICTURES", std::to_string(pictures).c_str());
    Session s;
    char status[128] = {};
    if (!s.Open(s_hub.game / "game", library)) std::printf("not opened: %s\n", s.error);
    else
    {
        s.family->start(s.game);
        s.family->status(s.game, status, sizeof(status));
    }
    Environment("RECOMP_RETRO_FAST", "");
    Environment("RECOMP_RETRO_PICTURES", "");
    return { s_hub.pictures, s_hub.sound, s_hub.sum, s_hub.log, s_hub.notices, status, Read(s_hub.game / "saves" / "Fast.sav") };
}

void Library(const fs::path& root)
{
    s_hub.settings.clear();
    s_hub.pad[0] = {}, s_hub.pad[1] = {};
    s_hub.mash = true;
    const Result plain = Fast(root, Game(), "", 400), quick = Fast(root, Game(), SNES_TEST_LIBRARY, 400);
    Check(plain.pictures == 400 && plain.sum == quick.sum && plain.sound == quick.sound && plain.save == quick.save && !plain.save.empty(),
          "compiled code gives the same 400 pictures, sound and save as the interpreter");
    Check(quick.notices.empty(), "and nobody says it isn't used");
    double part = 0;
    Check(std::sscanf(quick.status.c_str(), "compiled %lf", &part) == 1 && part > 99, "nearly all instructions were compiled ones");
    Check(plain.status == "compiled 0.0 %", "without a library none");
    // The same game behind a copier's 512 bytes: a library is made from the whole file and must be known by the whole file
    Bytes copied(512, 0);
    const Bytes game = Game();
    copied.insert(copied.end(), game.begin(), game.end());
    const Result behind = Fast(root, copied, SNES_TEST_LIBRARY_COPIED, 400);
    part = 0;
    Check(behind.sum == plain.sum && behind.save == plain.save && behind.notices.empty(), "a file with a copier's header and its own library: the same");
    Check(std::sscanf(behind.status.c_str(), "compiled %lf", &part) == 1 && part > 99, "nearly all of it compiled too");
    // A program that starts the Super FX and runs on in the cartridge, which the chip has now: compiled code has to stop there at once
    // (its code_changed), because the 65816 reads other bytes than the program's. 70:0200 tells which ones ran: B3, or A2 for the program's
    const Bytes held(held_game, held_game + sizeof held_game);
    for (const char* library : { "", SNES_TEST_LIBRARY_HELD })
    {
        const Result r = Fast(root, held, library, 60);
        Check(r.save.size() == 0x8000 && r.save[0x200] == 0xB3, *library ? "and compiled code gives way to the chip" : "the chip takes the cartridge");
        Check(!*library || (r.notices.empty() && r.status != "compiled 0.0 %"), "with its library in use");
    }
    Bytes other = Game();
    other[0x1F00] ^= 1; // (no code lies there)
    const Result foreign = Fast(root, other, SNES_TEST_LIBRARY, 30);
    Check(foreign.pictures == 30 && Has(foreign.notices, "from another file") && foreign.status == "compiled 0.0 %", "another file's library isn't used");
    const Result old = Fast(root, Game(), SNES_TEST_LIBRARY_OLD, 30);
    Check(old.pictures == 30 && Has(old.notices, "another version"), "nor another version's");
    s_hub.settings["snes.compiled"] = "0";
    const Result off = Fast(root, Game(), SNES_TEST_LIBRARY, 400);
    Check(off.sum == plain.sum && off.status == "compiled 0.0 %" && Has(off.notices, "settings ask"), "nor when the settings say so");
    s_hub.settings.clear();
    s_hub.mash = false;
    {
        s_hub.game = root / "Again";
        Write(s_hub.game / "game" / kRetroGameFile, Game());
        Session s;
        Check(s.Open(s_hub.game / "game", SNES_TEST_LIBRARY), "opens with its library");
        s.Start();
        WaitPictures(10);
        s.family->reset(s.game);
        WaitPictures(40);
        s.Stop();
        char status[128] = {};
        s.family->status(s.game, status, sizeof(status));
        part = 0;
        Check(std::sscanf(status, "compiled %lf", &part) == 1 && part > 99, "after a reset the compiled code is used as before");
    }

    // The rate the family names is the console's: 32,000 pairs of sound a second
    Bytes european = Game();
    european[0x7FD9] = 2;
    for (const auto& [file, rate] : { std::pair{ Game(), 60.0988 }, std::pair{ european, 50.0070 } })
    {
        const Result r = Fast(root, file, "", 600);
        const double sound = (double)r.sound / (double)r.pictures * rate;
        Check(std::abs(sound - 32000) < 60, rate > 55 ? "60 pictures a second" : "50 for a European cartridge");
        if (std::abs(sound - 32000) >= 60) std::printf("  %.1f pairs a second\n", sound);
        s_hub.game = root / "Rate";
        Write(s_hub.game / "game" / kRetroGameFile, file);
        Session s;
        s.Open(s_hub.game / "game");
        s.Start();
        WaitPictures(5);
        const auto t0 = std::chrono::steady_clock::now();
        const uint64_t from = Pictures();
        std::this_thread::sleep_for(std::chrono::seconds(2));
        const double seen = (double)(Pictures() - from) / std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        s.Stop();
        // (a busy PC may be slower, and after a stall the kit makes up for 100 ms at most: 6 pictures in these 2 seconds)
        Check(seen < rate + 5, "and never faster than that");
    }
}

void Others(const fs::path& root)
{
    const Bytes chip(chip_game, chip_game + sizeof chip_game), lost(lost_game, lost_game + sizeof lost_game);
    const Result fx = Fast(root, chip, "", 60);
    Check(fx.pictures == 60 && fx.save.size() == 0x8000 && fx.save[0x100] == 0xBA && fx.save[0x101] == 0x13,
          "a Super FX cartridge runs, and its chip's RAM is the save");
    Bytes bare = chip;
    bare[0x7FD6] = 0x14; // the same without a battery
    Check(Fast(root, bare, "", 60).save.empty(), "without a battery it isn't kept");
    const Result r = Fast(root, lost, "", 120);
    const char* words = "start-up program";
    const size_t at = r.notices.find(words);
    Check(r.pictures == 120 && at != std::string::npos, "a sound program that gets lost: the player is told, the game goes on");
    size_t sentences = 0;
    for (size_t p = 0; (p = r.notices.find("so the sound has stopped", p)) != std::string::npos; p++) sentences++;
    Check(sentences == 1, "once");

    // An NES in the same program: MesenCE's classes of one name mustn't be taken for each other's
    const Result before = Fast(root, Game(), "", 120);
    {
        s_hub.game = root / "Nes";
        Write(s_hub.game / "game" / kRetroGameFile, Bytes(nes_game, nes_game + sizeof nes_game));
        Session nes("nes");
        Check(nes.Open(s_hub.game / "game"), "an NES game opens in the same program");
        const uint64_t sound = s_hub.sound;
        nes.Start();
        Check(WaitPictures(40), "and runs");
        nes.Stop();
        Check(s_hub.w == 256 && s_hub.h == 224 && s_hub.rate == 48000 && s_hub.sound > sound, "with its own picture and sound");
        Check(Read(s_hub.game / "saves" / "Nes.sav").size() == 0x2000, "and its save");
    }
    Check(Fast(root, Game(), "", 120).sum == before.sum, "and the SNES runs behind it as before");
}

#ifdef __linux__
// The disk is full: the system takes no more than 4 KB a file, so the new save (8 KB) is cut off, whatever the kit calls it while
// it is being written. The old save stays, and the player hears it.
void FullDisk(const fs::path& root)
{
    s_hub.game = root / "Full";
    const fs::path save = s_hub.game / "saves" / "Full.sav";
    Write(s_hub.game / "game" / kRetroGameFile, Game());
    Bytes old(0x2000, 0x55);
    old[0] = 9;
    Write(save, old);
    signal(SIGXFSZ, SIG_IGN);   // (a write past the limit fails, as on a full disk, instead of ending the test)
    rlimit room{};
    getrlimit(RLIMIT_FSIZE, &room);
    const rlimit full{ 0x1000, room.rlim_max };
    Check(setrlimit(RLIMIT_FSIZE, &full) == 0, "the limit is set");
    s_hub.notices.clear();
    Session s;
    Check(s.Open(s_hub.game / "game"), "a game opens");
    s.Start();
    WaitPictures(60);
    Check(Read(save) == old, "a full disk: the old save stays whole");
    {
        std::lock_guard g(s_hub.lock);
        Check(Has(s_hub.notices, "The game's save couldn't be written."), "and that is said");
    }
    setrlimit(RLIMIT_FSIZE, &room); // room again
    s.Stop();
    const Bytes now = Read(save);
    Check(now.size() == old.size() && now[0] == 10 && now[0x1FFF] == 0x55, "with room again it is written after all");
}

// Ended in the middle of it, again and again: there is always a whole save, never an older one than before
void Ended(const fs::path& root)
{
    s_hub.game = root / "Ended";
    const fs::path save = s_hub.game / "saves" / "Ended.sav";
    Bytes busy = Game();
    busy[family_game_busy] = 0x1A; // INC A instead of a NOP: the save changes in every picture
    Write(s_hub.game / "game" / kRetroGameFile, busy);
    Write(save, Bytes(0x2000, 0));
    int whole = 0, forward = 0, last = 0, alone = 0;
    constexpr int kTimes = 25;
    for (int i = 0; i < kTimes; i++)
    {
        const pid_t child = fork();
        if (child == 0)
        {
            Environment("RECOMP_RETRO_FAST", "1");
            Session s;
            if (!s.Open(s_hub.game / "game")) _exit(1);
            s.family->start(s.game);
            _exit(0);
        }
        // Wait until this start has reached the save once (written every 300 pictures; 5 minutes against a hang, or until the child ends by
        // itself), then end it a different moment later each time: now and then in the middle of writing the next save.
        bool ended_alone = false;
        for (int t = 0; t < 300000; t++)
        {
            const Bytes b = Read(save);
            if (b.size() == 0x2000 && b[0] > last) break;
            if (waitpid(child, nullptr, WNOHANG) == child) { ended_alone = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        alone += ended_alone;
        std::this_thread::sleep_for(std::chrono::microseconds((i * 7919) % 120000));
        if (!ended_alone)
        {
            kill(child, SIGKILL);
            waitpid(child, nullptr, 0);
        }
        const Bytes b = Read(save);
        whole += b.size() == 0x2000;
        forward += !b.empty() && b[0] >= last;
        last = b.empty() ? last : b[0];
    }
    Check(whole == kTimes && forward == kTimes, "ended while playing and saving: the save is always whole");
    Check(last > 0, "and did go on");
    Check(alone == 0, "no start ended by itself (it couldn't open the game)");
    std::printf("ended %d times, %d of its starts are in the save, %d ended by themselves\n", kTimes, last, alone);
}
#endif

int Play(int argc, char** argv)
{
    std::string file, library, pictures = "600";
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        if (a == "--mash") s_hub.mash = true;
        else if (a == "--play" && i + 1 < argc) file = argv[++i];
        else if (a == "--library" && i + 1 < argc) library = argv[++i];
        else if (a == "--pictures" && i + 1 < argc) pictures = argv[++i];
    }
    const fs::path root = OwnFolder(u8"recomparch_snes_play_");
    s_hub.game = root / "Play";
    Write(s_hub.game / "game" / kRetroGameFile, Read(file));
    Environment("RECOMP_RETRO_FAST", "1");
    Environment("RECOMP_RETRO_PICTURES", pictures.c_str());
    bool ok;
    {
        Session s;
        ok = s.Open(s_hub.game / "game", library);
        if (!ok) std::printf("not opened: %s\n", s.error);
        else
        {
            const auto t0 = std::chrono::steady_clock::now();
            s.family->start(s.game);
            const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            const Bytes list = Read(s_hub.game / kRetroMissedFile);
            std::printf("%llu pictures, sum %016llX, sound %llu loud %llu, %.0f a second, %zu places missed\n%s%s", (unsigned long long)s_hub.pictures,
                        (unsigned long long)s_hub.sum, (unsigned long long)s_hub.sound, (unsigned long long)s_hub.loud, (double)s_hub.pictures / took,
                        (size_t)std::count(list.begin(), list.end(), '\n'), s_hub.log.c_str(), s_hub.notices.c_str());
            if (const char* to = std::getenv("SNES_MISSED_TO")) Write(to, list);   // (for the next build of the game's code)
        }
    }
    fs::remove_all(root);
    return !ok;
}
}   // namespace

int main(int argc, char** argv)
{
    if (argc > 1) return Play(argc, argv);
    // (a folder with letters no single Windows code page has, as in a player's name)
    const fs::path root = OwnFolder(u8"recomparch_snes_family_test_é_ñ_ポ_");
#ifdef __linux__
    Ended(root); // (before there are threads: it forks)
#endif
    Family(root);
    Library(root);
    Others(root);
#ifdef __linux__
    FullDisk(root);
#endif
    fs::remove_all(root);
    std::printf(s_failed ? "%d of %d checks FAILED\n" : "all SNES family tests passed (%d of %d failed)\n", s_failed, s_checks);
    return s_failed != 0;
}
