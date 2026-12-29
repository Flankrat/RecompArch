// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_ws_family_test: the WonderSwan family as the hub drives it, with a made-up hub: opening a game file, pictures and sound
// at the console's rate, sideways and upright, the buttons of both ways to hold it, the settings, what cartridge and console keep
// in the save file, pause, reset, the list of missed code, a library of compiled code against the interpreter, libraries that
// don't fit, files that aren't games, a program that is stopped or ended while it saves, one that hangs, a full disk. The games are ours
// (make_family.py). What the kit does for every console (backups, saves that can't be read) is tested with the Game Boy's.
// Usage: recomparch_ws_family_test [--play <game.ws> [--library <file>] [--pictures N] [--mash] [--missed <file>] [--shot <file.ppm>] [--mono]]
//   --play: runs one game file as fast as it goes and prints check numbers of what came out. --mash: buttons held in turn.
//   --missed: the list of code that wasn't compiled, for the next build. --shot: the last picture. --mono: the first WonderSwan
#include <cstdint>
#include "ws_family_game.inc"
#include "platform/save_file.h"
#include "retro/retro_family.h"
#include "retro_mesen/ws_cartridge.h"
#include "retro_mesen/ws_family.h"

#include <algorithm>
#include <atomic>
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

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN   // (the network's header has a macro called s_host)
#endif
#include <windows.h>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
typedef std::vector<uint8_t> Bytes;

namespace
{
constexpr size_t kSave = 0x8000;   // the cartridge's memory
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
    RaPad pad = {};
    bool mash = false;
    uint64_t pictures = 0, sound = 0, loud = 0, seen = 7, heard = 7, side[2] = {};   // side: how much came out on the left and on the right
    uint32_t rate = 0, w = 0, h = 0;
    std::vector<uint32_t> last;
    std::string log, notices;
    uint32_t Dot(uint32_t x, uint32_t y) const { return last[(size_t)y * w + x] & 0xFFFFFF; }
} s_hub;

std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return { u.begin(), u.end() };
}
void Sum(uint64_t& sum, const void* p, size_t n)
{
    for (const uint8_t *b = (const uint8_t*)p, *e = b + n; b < e; b++) sum = (sum ^ *b) * 0x100000001B3ull;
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
    s_hub.w = f->width, s_hub.h = f->height;
    s_hub.last.clear();
    for (uint32_t y = 0; y < f->height; y++)
    {
        const uint32_t* row = (const uint32_t*)((const char*)f->pixels + (size_t)y * f->pitch);
        s_hub.last.insert(s_hub.last.end(), row, row + f->width);
    }
    Sum(s_hub.seen, s_hub.last.data(), s_hub.last.size() * 4);
    return RA_OK;
}
int Audio(const RaHost*, const RaAudioBlock* b)
{
    std::lock_guard g(s_hub.lock);
    s_hub.sound += b->frames;
    s_hub.rate = b->rate;
    for (uint32_t i = 0; i < b->frames * b->channels; i++)
    {
        const int v = std::abs(((const int16_t*)b->samples)[i]);
        s_hub.loud += v > 200, s_hub.side[i % 2] += (uint64_t)v;
    }
    Sum(s_hub.heard, b->samples, b->frames * b->channels * 2u);
    return RA_OK;
}
int Pad(const RaHost*, uint32_t port, RaPad* out)
{
    std::lock_guard g(s_hub.lock);
    if (port) return RA_ERR_ARGS;
    *out = s_hub.pad;
    if (s_hub.mash)   // each button for 8 pictures, then 8 without; the right stick too
    {
        static const uint16_t turn[8] = { 0x0010, 0x1000, 0x0008, 0x0002, 0x4000, 0x0004, 0x0200, 0x0001 };
        const uint64_t n = s_hub.pictures;
        out->connected = 1;
        out->buttons = n % 16 < 8 ? turn[n / 16 % 8] : 0;
        out->rx = n / 128 % 3 == 1 ? 32000 : 0;
        out->ry = n / 128 % 3 == 2 ? -32000 : 0;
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
template <class Row, size_t N> Bytes Whole(const Row (&rows)[N])   // (the file is written down without its empty parts)
{
    Bytes b(0x40000, 0xFF);
    for (const Row& r : rows) std::copy_n(r.b, 16, b.begin() + r.at);
    return b;
}
Bytes Game() { return Whole(family_game); }

struct Session
{
    ~Session()
    {
        if (thread.joinable()) Stop();
        RetroFamily_Close(game);
    }
    const RaFamily* family = Ws_Family(RA_FAMILY_ABI);
    RaGame* game = nullptr;
    std::thread thread;
    char error[512] = {};

    bool Open(const fs::path& install, const std::string& library = "")
    {
        const std::string dir = Utf8(install);
        RaGameInfo info{};
        info.struct_size = sizeof(info);
        info.game_id = "WS00000000";
        info.console = "ws";
        info.core = "core_ws";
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
bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
std::string Text(const fs::path& p)
{
    const Bytes b = Read(p);
    return { b.begin(), b.end() };
}
unsigned Word(const Bytes& b, size_t at) { return b.size() > at + 1 ? b[at] | (unsigned)b[at + 1] << 8 : 0xFFFFu; }
// The console's buttons as the games write them down: bits 0 to 3 Y1 to Y4, 4 to 7 X1 to X4, 9 Start, 10 A, 11 B
enum { Y1 = 1, Y2 = 2, Y3 = 4, Y4 = 8, X1 = 0x10, X2 = 0x20, X3 = 0x40, X4 = 0x80, Start = 0x200, A = 0x400, B = 0x800 };

void Family(const fs::path& root)
{
    s_hub.game = root / "Counter";
    const fs::path install = s_hub.game / "game", save = s_hub.game / "saves" / "Counter.sav";
    Write(install / kRetroGameFile, Game());
    const RaFamily* f = Ws_Family(RA_FAMILY_ABI);
    Check(f && !Ws_Family(RA_FAMILY_ABI + 1), "only this program's interface version");
    Check(f && !std::strcmp(f->id, "ws") && !std::strcmp(f->name, "WonderSwan") && f->setting_count == 4, "its name and its settings");

    Session s;
    Check(s.Open(install), "opens a game file");
    s.Start();
    Check(WaitPictures(60), "pictures come");
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.w == 224 && s_hub.h == 144 && s_hub.rate == 24000, "the picture's size and the sound's rate");
        Check(s_hub.Dot(0, 0) == 0xFF0000 && s_hub.Dot(7, 7) == 0xFF0000 && s_hub.Dot(8, 0) == 0x00FF00 && s_hub.Dot(0, 8) == 0x00FF00 &&
                  s_hub.Dot(223, 143) == 0x00FF00, "in colour, the red corner upper left");
        Check(s_hub.sound > 60 * 300 && s_hub.loud > 20000, "sound comes with them");
        Check(s_hub.side[0] > 3 * s_hub.side[1] && s_hub.side[1] > 0, "the left side on the left");   // (15 to 4: make_family.py)
        Check(!Word(Read(save), 4) && Word(Read(save), 0) == 1, "the cartridge's memory is written once it is quiet: the first start");
        s_hub.pad.connected = 1;
    }
    // sideways: the cross is X, the right stick and the shoulders are Y
    const auto press = [&](unsigned buttons, int lx, int ly, int rx, int ry, int lt, int rt, unsigned want, const char* what) {
        {
            std::lock_guard g(s_hub.lock);
            s_hub.pad.buttons = (decltype(s_hub.pad.buttons))buttons;
            s_hub.pad.lx = (decltype(s_hub.pad.lx))lx, s_hub.pad.ly = (decltype(s_hub.pad.ly))ly;
            s_hub.pad.rx = (decltype(s_hub.pad.rx))rx, s_hub.pad.ry = (decltype(s_hub.pad.ry))ry;
            s_hub.pad.lt = (decltype(s_hub.pad.lt))lt, s_hub.pad.rt = (decltype(s_hub.pad.rt))rt;
        }
        WaitPictures(45);
        const unsigned got = Word(Read(save), 4);
        Check(got == want, what);
        if (got != want) std::printf("  %03X, not %03X\n", got, want);
    };
    press(0x0001 | 0x0008 | 0x1000 | 0x0010, 0, 0, 0, 0, 0, 0, X1 | X2 | A | Start, "sideways: up, right, A and Start");
    press(0x4000, -30000, -30000, 0, 0, 0, 0, X3 | X4 | B, "the left stick down and left, X is B");
    press(0x2000, 0, 0, 30000, 30000, 0, 0, Y1 | Y2 | A, "the right stick up and right, B is A");
    press(0x8000 | 0x0100, 0, 0, 0, 0, 0, 255, Y1 | Y3 | B, "Y is B, the left shoulder Y1, the right trigger Y3");
    press(0x0200, 0, 0, 0, 0, 255, 0, Y2 | Y4, "the right shoulder Y2, the left trigger Y4");
    press(0x0001 | 0x0002 | 0x0004, 0, 0, 0, 0, 0, 0, X4, "never up with down");
    s_hub.lock.lock(), s_hub.settings["ws.hold"] = "tall", s_hub.lock.unlock();
    f->apply_settings(s.game);
    // upright: the console's left side is down, so what was right (2) is up, up (1) is left, left (4) is down, down (3) is right
    press(0x0001 | 0x1000, 0, 0, 0, 0, 0, 0, Y2 | X4, "upright: up, and the lowest face button");
    press(0x2000 | 0x4000 | 0x8000, 30000, 0, 0, 0, 0, 0, Y3 | X1 | X2 | X3, "right, and the other three face buttons");
    press(0x0002 | 0x0100, 0, 0, 0, 0, 0, 255, Y4 | A | B, "down; the shoulders are A and B");
    press(0x0004 | 0x0010, 0, 0, 0, -30000, 0, 0, Y1 | X4 | Start, "left, the right stick down, Start");
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.w == 144 && s_hub.h == 224 && s_hub.Dot(0, 223) == 0xFF0000 && s_hub.Dot(7, 216) == 0xFF0000 && s_hub.Dot(8, 223) == 0x00FF00 &&
                  s_hub.Dot(0, 0) == 0x00FF00, "and the picture is turned: the red corner is lower left");
        s_hub.settings.clear();
        s_hub.pad = {};
    }

    f->pause(s.game, 1);
    const uint64_t still = Pictures();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    Check(Pictures() <= still + 1 && f->state(s.game) == RA_STATE_PAUSED, "paused: no picture comes, but for one that had begun");
    f->pause(s.game, 0);
    Check(WaitPictures(3), "and goes on");

    f->reset(s.game);
    WaitPictures(40);
    s.Stop();
    Bytes now = Read(save);
    Check(now.size() == kSave && Word(now, 0) == 2, "reset starts the program again and keeps the cartridge's memory");
    Check(Has(Text(s_hub.game / kRetroMissedFile), family_game_hidden), "code that wasn't compiled is noted");
    Check(Has(s_hub.notices, "Playing without its compiled code: the game's code isn't built."), "the player hears that there is no compiled code");
    const auto play = [&](const fs::path& where) {
        Session again;
        const bool ok = again.Open(where);
        if (!ok) return std::printf("not opened: %s\n", again.error), false;
        again.Start();
        WaitPictures(20);
        again.Stop();
        return true;
    };
    Check(play(install) && Word(now = Read(save), 0) == 3 && now.size() == kSave, "the save is loaded");
    now.resize(0x2000);   // as a program that takes this cartridge's memory for 64 Kbit keeps it
    Write(save, now);
    Check(play(install) && Word(now = Read(save), 0) == 4 && now.size() == kSave, "also one of 8 KB");
    now.insert(now.end(), 0x100, 0x77);
    Write(save, now);
    Check(play(install) && Word(now = Read(save), 0) == 5 && now.size() == kSave, "and one with something of another program's behind it");

    // the console's own memory behind the cartridge's, kept as it is, also by the first WonderSwan, whose is smaller
    now.resize(kSave + 0x800);
    for (size_t i = 0; i < 0x800; i++) now[kSave + i] = (uint8_t)(i * 7 + i / 256);
    const Bytes own(now.begin() + kSave, now.end());
    Write(save, now);
    Check(play(install) && Word(now = Read(save), 0) == 6 && now.size() == kSave + 0x800 && std::equal(own.begin(), own.end(), now.begin() + kSave),
          "what the console keeps stays behind it");
    s_hub.settings["ws.model"] = "mono";
    s_hub.game = root / "Shades";
    fs::create_directories(s_hub.game / "saves");
    Write(s_hub.game / "game" / kRetroGameFile, Whole(family_mono));
    Bytes both(kSave, 0);
    both.insert(both.end(), own.begin(), own.end());
    Write(s_hub.game / "saves" / "Shades.sav", both);
    {
        Session m;
        Check(m.Open(s_hub.game / "game"), "opens a game without colours on the first WonderSwan");
        m.Start();
        WaitPictures(10);
        {
            std::lock_guard g(s_hub.lock);
            Check(s_hub.Dot(0, 0) == 0xFFFFFF && s_hub.Dot(8, 8) == 0, "white and black");
            s_hub.settings["ws.shades"] = "screen";
        }
        f->apply_settings(m.game);
        WaitPictures(45);   // (and the save is written)
        std::lock_guard g(s_hub.lock);
        const uint32_t light = s_hub.Dot(0, 0), dark = s_hub.Dot(8, 8);
        Check(light != 0xFFFFFF && dark && (light >> 8 & 255) > (dark >> 8 & 255) + 100 && (light >> 8 & 255) > (light & 255), "or like its screen");
    }
    now = Read(s_hub.game / "saves" / "Shades.sav");
    Check(now.size() == kSave + 0x800 && Word(now, 0) == 1 && std::equal(own.begin(), own.end(), now.begin() + kSave),
          "its own memory is smaller: the rest of a Color's stays in the file");
    s_hub.settings["ws.shades"] = "";
    s_hub.game = root / "Counter";
    {
        Session m;   // (made for the Color: gets one)
        Check(m.Open(install), "a Color game with the first WonderSwan asked for");
        m.Start();
        WaitPictures(10);
        std::lock_guard g(s_hub.lock);
        Check(s_hub.Dot(0, 0) == 0xFF0000, "plays on a Color");
    }
    s_hub.settings.clear();

    // a cartridge with a clock, and one with an EEPROM that is played upright
    s_hub.game = root / "Clock";
    Write(s_hub.game / "game" / kRetroGameFile, Whole(family_clock));
    Check(play(s_hub.game / "game") && (now = Read(s_hub.game / "saves" / "Clock.sav")).size() == kSave + 19 && Word(now, 0) == 1,
          "the clock's 19 bytes stand behind the cartridge's memory");
    if (now.size() == kSave + 19)
    {
        now[kSave] = 0x24, now[kSave + 1] = 0x06, now[kSave + 2] = 0x15;   // June 15, 2024
        Write(s_hub.game / "saves" / "Clock.sav", now);
        Check(play(s_hub.game / "game") && Word(now = Read(s_hub.game / "saves" / "Clock.sav"), 0) == 2 && now[kSave] == 0x24 && now[kSave + 1] == 0x06 &&
                  now[kSave + 2] == 0x15, "and are loaded");
        // the clock going on is no save: written once for the game's own number, and at most once more at the end, however long it runs
        static std::atomic<int> s_written;
        s_written = 0;
        g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return s_written += to.filename() == "Clock.sav", false; };
        {
            Session s;
            Check(s.Open(s_hub.game / "game"), "opens again");
            s.Start();
            WaitPictures(40);
            std::this_thread::sleep_for(std::chrono::milliseconds(4500));   // (four seconds of the PC's clock begin in it at least)
            WaitPictures(40);
        }
        g_saveFileFailRename = nullptr;
        Check(s_written >= 1 && s_written <= 2, "the clock going on makes no save");
        if (s_written < 1 || s_written > 2) std::printf("  written %d times\n", s_written.load());
    }
    s_hub.game = root / "Upright";
    Write(s_hub.game / "game" / kRetroGameFile, Whole(family_upright));
    Check(play(s_hub.game / "game"), "opens a game that wants the console upright");
    Check(s_hub.w == 144 && s_hub.h == 224 && s_hub.Dot(0, 223) == 0xFF0000, "it is, without being told");
    Check(!fs::exists(s_hub.game / "saves" / "Upright.sav"), "a game that keeps nothing leaves no save file");

    // a cartridge that keeps an EEPROM. The program's write is the last thing it does with it, and it must be in the file all the same
    s_hub.game = root / "Eeprom";
    Write(s_hub.game / "game" / kRetroGameFile, Whole(family_eeprom));
    Check(play(s_hub.game / "game") && (now = Read(s_hub.game / "saves" / "Eeprom.sav")).size() == 128, "a cartridge's EEPROM is the save file");
    const unsigned first = Word(now, 10);
    Check(play(s_hub.game / "game") && Word(now = Read(s_hub.game / "saves" / "Eeprom.sav"), 10) == ((first + 1) & 0xFFFF) && now.size() == 128,
          "it is loaded, and the last word written is in it");

    // files that aren't games
    Session bad;
    const auto refused = [&](const char* name, const Bytes& file) {
        Write(root / name / kRetroGameFile, file);
        return !bad.Open(root / name) && Has(bad.error, "WonderSwan game");
    };
    Check(refused("Sevens", Bytes(0x10000, 7)), "a file that isn't one");
    Check(refused("Byte", Bytes(1, 7)), "one byte");
    Bytes longer = Game();
    longer.push_back(0);
    Check(refused("Longer", longer), "a cartridge and a byte");
    Bytes nowhere = Game();
    nowhere[nowhere.size() - 12] = 0x00;
    Check(refused("Nowhere", nowhere), "a start outside the cartridge");
    Bytes other = Game();
    other[other.size() - 3] = 7;
    Write(root / "Other" / kRetroGameFile, other);
    Check(!bad.Open(root / "Other") && Has(bad.error, "hardware that RecompArch doesn't know"), "a cartridge of an unknown kind says so");
    Check(!bad.Open(root / "None") && Has(bad.error, "can't be read"), "no file at all");
    Check(!WsCartridge(nullptr, 0) && !WsCartridge(Bytes(0x20000).data(), 0x20000) && WsCartridge(Game().data(), 0x40000), "and what the hub asks agrees");
}

struct Result
{
    uint64_t pictures, sound, seen, heard;
    std::string log, notices, status, missed;
    Bytes save;
};
// So many pictures of a game file, as fast as they come, from an empty save
Result Fast(const fs::path& root, const Bytes& file, const char* library, int pictures)
{
    s_hub.game = root / "Fast";
    fs::remove_all(s_hub.game);
    Write(s_hub.game / "game" / kRetroGameFile, file);
    s_hub.pictures = s_hub.sound = s_hub.loud = 0, s_hub.seen = s_hub.heard = 7;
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
    return { s_hub.pictures, s_hub.sound, s_hub.seen, s_hub.heard, s_hub.log, s_hub.notices, status, Text(s_hub.game / kRetroMissedFile),
             Read(s_hub.game / "saves" / "Fast.sav") };
}
double Share(const std::string& status) // how much was compiled, in percent
{
    double part = -1;
    return std::sscanf(status.c_str(), "compiled %lf", &part) == 1 ? part : -1;
}

void Library(const fs::path& root)
{
    s_hub.settings.clear();
    s_hub.pad = {};
    s_hub.mash = true;
    const Result plain = Fast(root, Game(), "", 400), quick = Fast(root, Game(), WS_TEST_LIBRARY, 400);
    Check(plain.pictures == 400 && plain.seen == quick.seen && plain.sound == quick.sound && plain.heard == quick.heard && plain.save == quick.save &&
              !plain.save.empty(), "compiled code gives the same 400 pictures, sound and save as the interpreter");
    Check(quick.notices.empty(), "and nobody says it isn't used");
    // (the instructions right behind the interrupt that wakes the program, and the hidden routine, are the interpreter's)
    Check(Share(quick.status) > 70 && Share(quick.status) < 100, "most of the time went into compiled code, but not into the hidden routine");
    if (Share(quick.status) <= 70) std::printf("  %s\n%s", quick.status.c_str(), quick.log.c_str());
    Check(Has(quick.missed, family_game_hidden) && std::count(quick.missed.begin(), quick.missed.end(), '\n') < 5, "which is noted, and little else");
    Check(plain.status == "compiled 0.0 %", "without a library none");
    Bytes other = Game();
    other[0x9000] ^= 1; // (no code lies there)
    const Result foreign = Fast(root, other, WS_TEST_LIBRARY, 30);
    Check(foreign.pictures == 30 && Has(foreign.notices, "from another file") && foreign.status == "compiled 0.0 %", "another file's library isn't used");
    const Result old = Fast(root, Game(), WS_TEST_LIBRARY_OLD, 30);
    Check(old.pictures == 30 && Has(old.notices, "another version"), "nor another version's");
    s_hub.settings["ws.compiled"] = "0";
    const Result off = Fast(root, Game(), WS_TEST_LIBRARY, 400);
    Check(off.seen == plain.seen && off.status == "compiled 0.0 %" && Has(off.notices, "settings ask"), "nor when the settings say so");
    Check(off.missed.empty(), "and then nothing is noted as missing");
    s_hub.settings.clear();
    s_hub.mash = false;
    {
        s_hub.game = root / "Again";
        Write(s_hub.game / "game" / kRetroGameFile, Game());
        Session s;
        Check(s.Open(s_hub.game / "game", WS_TEST_LIBRARY), "opens with its library");
        s.Start();
        WaitPictures(10);
        s.family->reset(s.game);
        WaitPictures(40);
        s.Stop();
        char status[128] = {};
        s.family->status(s.game, status, sizeof(status));
        Check(Share(status) > 70, "after a reset the compiled code is used as before");
    }

    // The rate the family names is the console's: 24,000 pairs of sound a second
    const Result r = Fast(root, Game(), "", 600);
    const double sound = (double)r.sound / (double)r.pictures * 75.4717;
    Check(std::abs(sound - 24000) < 60, "75.47 pictures a second");
    if (std::abs(sound - 24000) >= 60) std::printf("  %.1f pairs a second\n", sound);
    s_hub.game = root / "Rate";
    Write(s_hub.game / "game" / kRetroGameFile, Game());
    Session s;
    s.Open(s_hub.game / "game");
    s.Start();
    WaitPictures(5);
    const auto t0 = std::chrono::steady_clock::now();
    const uint64_t from = Pictures();
    std::this_thread::sleep_for(std::chrono::seconds(2));
    const double seen = (double)(Pictures() - from) / std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    s.Stop();
    // (a busy PC may be slower, and after a stall the kit makes up for 100 ms at most: 8 pictures in these 2 seconds)
    Check(seen < 75.47 + 8, "and never faster than that");
}

// When recompiled code may run, and when it has to come back: make_family.py's rules() says what each number is
void Rules(const fs::path& root)
{
    s_hub.settings.clear();
    s_hub.pad = {};
    s_hub.mash = false;
    const Bytes game = Whole(family_rules);
    const Result plain = Fast(root, game, "", 60), quick = Fast(root, game, WS_TEST_LIBRARY_RULES, 60);
    Check(quick.notices.empty() && Share(quick.status) > 60, "the rules' game runs compiled");
    if (Share(quick.status) <= 60) std::printf("  %s\n%s%s", quick.status.c_str(), quick.notices.c_str(), quick.log.c_str());
    for (const Result* r : { &plain, &quick })
    {
        const auto is = [&](size_t at, unsigned low, unsigned high, const char* what) {
            const unsigned v = Word(r->save, at);
            Check(v >= low && v <= high, what);
            if (v < low || v > high) std::printf("  %s: %04X, not %04X to %04X\n", r == &plain ? "interpreted" : "compiled", v, low, high);
        };
        is(0x00, 1, 1, "the rules' game comes to its end");
        is(0x10, 0x1111, 0x1111, "the first bank's code");
        is(0x12, 0x2222, 0x2222, "the second bank's at the same address");
        is(0x14, 0x0203, 0x0203, "code knows its offset");
        is(0x16, 0x0103, 0x0103, "also when the same bytes have another");
        is(0x18, 66, 100, "the serial line's interrupt comes when the byte is sent (800 clocks, 8 to 12 a round)");
        is(0x1A, 0, 2, "and at once when it was ready before");
        is(0x1C, 1000, 4500, "a picture's rounds, with sound copies in between");
        is(0x1E, 100 - 40 + 2, 100 - 40 + 2 * 18, "after a bank switch the bytes fetched before still run, then the new ones");
        is(0x20, 0x100C, 0x100C, "a function goes on in the next bank");
        is(0x22, 0x200C, 0x200C, "but in the small windows in whatever the other one shows");
        is(0x24, 0x87, 0x87, "port A0");
        Check(Word(r->save, 0x26) == Word(plain.save, 0x26) && Word(plain.save, 0x26), "an interrupt meets the program at the same instruction");
    }
    Check(plain.save == quick.save && plain.seen == quick.seen && plain.heard == quick.heard, "all of it to the round as the interpreter does");
}

// The disk is full: the old save stays, and the player hears it. The writing of saves
// (platform/save_file.h) is told to fail where a full disk shows.
void FullDisk(const fs::path& root)
{
    for (const bool compiled : { false, true })
    {
        s_hub.game = root / "Full";
        fs::remove_all(s_hub.game);
        const fs::path save = s_hub.game / "saves" / "Full.sav";
        Write(s_hub.game / "game" / kRetroGameFile, Game());
        Bytes old(kSave, 0x55);
        old[0] = 9, old[1] = 0;
        Write(save, old);
        s_hub.notices.clear();
        Session s;
        Check(s.Open(s_hub.game / "game", compiled ? WS_TEST_LIBRARY : ""), "a game opens");
        g_saveFileFailClose = +[](const fs::path&) { return true; };
        s.Start();
        WaitPictures(60);
        Check(Read(save) == old, "a full disk: the old save stays whole");
        {
            std::lock_guard g(s_hub.lock);
            Check(Has(s_hub.notices, "The game's save couldn't be written."), "and that is said");
        }
        // room again
        g_saveFileFailClose = nullptr;
        s.Stop();
        const Bytes now = Read(save);
        Check(now.size() == old.size() && now[0] == 10 && now[kSave - 1] == 0x55, "with room again it is written after all");
    }
}

// Stopped or ended in the middle of it, again and again. Each time is a process of its own (EndedChild) that ends the way
// runtime/main.cpp does: as soon as start() is back. The busy game fills its memory with one number after the other: a save of two halves
// would show numbers next to each other that don't follow.
[[noreturn]] void EndNow(int code)   // (nothing is tidied up: no destructors, no waiting for threads)
{
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), (UINT)code);
    std::abort();
#else
    if (code == 9) kill(getpid(), SIGKILL);
    _exit(code);
#endif
}
// --ended <kill|stop|reset> <microseconds> <0|1: with its compiled code>, in the game's folder. Exit code 0: stopped, 9 (or the signal): ended
int EndedChild(const std::string& how, int after, bool compiled)
{
    s_hub.game = fs::current_path();
    const fs::path save = s_hub.game / "saves" / "Ended.sav";
    const unsigned before = Word(Read(save), 0);
    Environment("RECOMP_RETRO_FAST", "1");
    Session s;
    if (!s.Open(s_hub.game / "game", compiled ? WS_TEST_LIBRARY : "")) EndNow(3);
    if (compiled && !s_hub.notices.empty()) EndNow(6);   // (the library isn't used)
    std::thread([&] {
        if (!WaitPictures(1)) EndNow(4);
        // (ended: not before this start is in the save, or a slow PC would never get further)
        for (int i = 0; how == "kill" && Word(Read(save), 0) == before; i++)
        {
            if (i == 300000) EndNow(5);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (how == "kill" && after % 2)   // (every second time in the middle of writing: a few hundred microseconds from when a file changes)
        {
            std::error_code ec;
            // (what is being written lies beside the save under a helper's name; one that an earlier end has left is older than this)
            std::vector<fs::path> left;
            const auto writing = [&](bool look) {
                for (fs::directory_iterator it(save.parent_path(), ec), end; !ec && it != end; it.increment(ec))
                    if (SaveFile_IsHelper(it->path()) && std::find(left.begin(), left.end(), it->path()) == left.end())
                    {
                        if (!look) return true;
                        left.push_back(it->path());
                    }
                return false;
            };
            writing(true);
            const auto t0 = std::chrono::steady_clock::now();
            while (!writing(false) && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(60)) {}
            const auto at = std::chrono::steady_clock::now() + std::chrono::microseconds(after / 2 % 400);
            while (std::chrono::steady_clock::now() < at) {}
            EndNow(9);
        }
        std::this_thread::sleep_for(std::chrono::microseconds(after));
        if (how == "kill") EndNow(9);
        if (how == "reset") s.family->reset(s.game);
        s.family->stop(s.game);
    }).detach();
    s.family->start(s.game);
    EndNow(0);
}
int RunEnded(const std::string& how, int after, bool compiled)   // the exit code, 9 for one that was ended, -1: it didn't start
{
    const std::string after_text = std::to_string(after), code = compiled ? "1" : "0";
#ifdef _WIN32
    std::wstring exe(32768, 0);
    exe.resize(GetModuleFileNameW(nullptr, exe.data(), (DWORD)exe.size()));
    std::wstring line = L"\"" + exe + L"\" " + fs::path("--ended " + how + " " + after_text + " " + code).wstring();
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, s_hub.game.c_str(), &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit = 0;
    GetExitCodeProcess(pi.hProcess, &exit);
    CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    return (int)exit;
#else
    const std::string exe = fs::read_symlink("/proc/self/exe").string();
    const pid_t child = fork();
    if (child < 0) return -1;
    if (!child)
    {
        if (!chdir(s_hub.game.c_str())) execl(exe.c_str(), exe.c_str(), "--ended", how.c_str(), after_text.c_str(), code.c_str(), nullptr);
        _exit(127);
    }
    int state = 0;
    if (waitpid(child, &state, 0) != child) return -1;
    return WIFSIGNALED(state) ? WTERMSIG(state) : WEXITSTATUS(state);
#endif
}
void Ended(const fs::path& root)
{
    std::mt19937 random(267);
    for (const bool compiled : { false, true })
    {
        s_hub.game = root / "Ended";
        fs::remove_all(s_hub.game);
        const fs::path save = s_hub.game / "saves" / "Ended.sav";
        Write(s_hub.game / "game" / kRetroGameFile, Game());
        Write(save, Bytes(kSave, 0));
        unsigned last = 0;
        for (const char* how : { "kill", "stop", "reset" })
        {
            const int times = how[0] == 'k' ? 24 : 12;   // (24 stops in all, half of them straight after a reset)
            int whole = 0, right = 0, ends = 0;
            for (int i = 0; i < times; i++)
            {
                // (evenly filled before each start: what a stop left half filled and the next start's first fill would be two steps)
                Bytes start = Read(save);
                start.resize(kSave);
                std::fill(start.begin() + 0x10, start.end(), (uint8_t)0);
                // 2: a game that saves over eight pictures and then rests, as real ones do. (With 1 all of the save changes in every
                // picture: Stop has no pause to write that in and keeps the save from before, platform/save_rest.h)
                start[2] = 2;
                Write(save, start);
                const int code = RunEnded(how, (int)(random() % 60000) * 2 + i % 2, compiled);
                ends += code == (how[0] == 'k' ? 9 : 0);
                const Bytes b = Read(save);
                // (a picture may end while the game fills its memory: one step from a number to the one before it is right, more isn't;
                // a reset may come in the middle of a fill, and the stop in the middle of the first one after it: two)
                int steps = 0;
                for (size_t k = 0x12; k < b.size(); k++) steps += b[k] != b[k - 1];
                whole += b.size() == kSave && steps <= (how[0] == 'r' ? 2 : 1);
                // every start counts itself in the save, a reset once more if the program still got to run after it
                const unsigned now = Word(b, 0);
                right += now == last + 1 || (how[0] == 'r' && now == last + 2);
                last = now;
            }
            std::printf("%s, %s %d times: %d ended as they should, the save %d times whole and %d times up to date\n",
                        compiled ? "compiled" : "interpreted", how, times, ends, whole, right);
            Check(ends == times, "stopped or ended as it should be");
            Check(whole == times, "stopped or ended while playing and saving: the save is always whole");
            Check(right == times, "and this start is in it");
        }
    }
}

// A program that goes round and round without interrupts: Stop ends it all the same, and what it had saved is there
void Hangs(const fs::path& root)
{
    for (const bool compiled : { false, true })
    {
        s_hub.settings.clear();
        s_hub.pad = {};
        s_hub.game = root / (compiled ? "HangsC" : "HangsI");
        Write(s_hub.game / "game" / kRetroGameFile, Game());
        Session s;
        Check(s.Open(s_hub.game / "game", compiled ? WS_TEST_LIBRARY : ""), "opens");
        s.Start();
        WaitPictures(5);
        {
            std::lock_guard g(s_hub.lock);
            s_hub.pad.connected = 1, s_hub.pad.buttons = 0x5000;   // A and B
        }
        WaitPictures(20);
        const auto t0 = std::chrono::steady_clock::now();
        s.Stop();
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const Bytes b = Read(s_hub.game / "saves" / (compiled ? "HangsC.sav" : "HangsI.sav"));
        Check(took < 5 && Word(b, 4) == (A | B) && Word(b, 0) == 1, "a program that hangs is stopped, and its save written");
        if (took >= 5 || Word(b, 4) != (A | B)) std::printf("  %.1f s, buttons %03X\n", took, Word(b, 4));
        s_hub.pad = {};
    }
}

int Play(int argc, char** argv)
{
    std::string file, library, missed, shot, pictures = "600";
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        if (a == "--mash") s_hub.mash = true;
        else if (a == "--mono") s_hub.settings["ws.model"] = "mono";
        else if (a == "--play" && i + 1 < argc) file = argv[++i];
        else if (a == "--library" && i + 1 < argc) library = argv[++i];
        else if (a == "--pictures" && i + 1 < argc) pictures = argv[++i];
        else if (a == "--missed" && i + 1 < argc) missed = argv[++i];
        else if (a == "--shot" && i + 1 < argc) shot = argv[++i];
        else
        {
            std::printf("what is %s? (the usage stands at the top of tools/ws_test/family_main.cpp)\n", argv[i]);
            return 2;
        }
    }
    const fs::path root = OwnFolder(u8"recomparch_ws_play_");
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
            const std::string list = Text(s_hub.game / kRetroMissedFile);
            Bytes save = Read(s_hub.game / "saves" / "Play.sav");
            const Bytes game = Read(file);
            if (game.size() > 3 && game[game.size() - 3] == 1 && save.size() % kSave >= 19)   // (without the clock's part: no two runs start at the same time)
                save.erase(save.begin() + (std::ptrdiff_t)(save.size() / kSave * kSave), save.begin() + (std::ptrdiff_t)(save.size() / kSave * kSave + 19));
            uint64_t kept = 7;
            Sum(kept, save.data(), save.size());
            std::printf("%llu pictures %016llX, sound %llu %016llX loud %llu, save %zu %016llX\n%.0f a second, %zu lines in the list\n%s%s",
                        (unsigned long long)s_hub.pictures, (unsigned long long)s_hub.seen, (unsigned long long)s_hub.sound,
                        (unsigned long long)s_hub.heard, (unsigned long long)s_hub.loud, save.size(), (unsigned long long)kept,
                        (double)s_hub.pictures / took, (size_t)std::count(list.begin(), list.end(), '\n'), s_hub.log.c_str(), s_hub.notices.c_str());
            if (!missed.empty()) Write(missed, Bytes(list.begin(), list.end()));
            if (!shot.empty())
            {
                const std::string head = "P6 " + std::to_string(s_hub.w) + " " + std::to_string(s_hub.h) + " 255\n";
                Bytes out(head.begin(), head.end());
                for (const uint32_t c : s_hub.last)
                    for (int k = 16; k >= 0; k -= 8) out.push_back((uint8_t)(c >> k));
                Write(shot, out);
            }
        }
    }
    fs::remove_all(root);
    return !ok;
}
}   // namespace

int main(int argc, char** argv)
{
    if (argc == 5 && !std::strcmp(argv[1], "--ended")) return EndedChild(argv[2], std::atoi(argv[3]), argv[4][0] == '1');
    if (argc > 1) return Play(argc, argv);
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // (what was said isn't lost if the test itself falls over)
    // (a folder with letters no single Windows code page has, as in a player's name)
    const fs::path root = OwnFolder(u8"recomparch_ws_family_test_é_ñ_ポ_");
    Ended(root);
    Hangs(root);
    Family(root);
    Library(root);
    Rules(root);
    FullDisk(root);
    fs::remove_all(root);
    std::printf(s_failed ? "%d of %d checks FAILED\n" : "all WonderSwan family tests passed (%d of %d failed)\n", s_failed, s_checks);
    return s_failed != 0;
}
