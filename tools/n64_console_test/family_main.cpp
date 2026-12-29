// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_n64_family_test: the Nintendo 64 family as the hub drives it, with a made-up hub: opening a game file in its three byte
// orders, picture and sound, the buttons, the cartridge's save memory, pause, reset, compiled code against the interpreter, libraries
// that don't fit, files that aren't games, a program that is stopped or ended while it saves, one that hangs, a full disk. The game is
// ours (family.c). What the kit does for every console (backups, saves that can't be read) is tested with the Game Boy's.
// Usage: recomparch_n64_family_test [--play <game.z64> [--library <file>] [--pictures N] [--mash] [--missed <file>] [--shot <file.ppm>]
//                                   [--set <name>=<value>] [--record <file>] [--against <file>]]
//   --play: runs one game file as fast as it goes and prints check numbers of what came out. --mash: buttons held in turn.
//   --missed: the list of code that wasn't compiled, for the next build. --shot: the last picture. --set: one of the console's settings
//   --record: one line for each picture: instructions so far, sums of the processor's registers, of the picture and of the sound so far.
//   --against: such a record of another run. The first line that differs is printed, and the exit code is 3
#include <cstdint>
#include "family.inc"
#include "n64/n64_card.h"
#include "n64/n64_console.h"
#include "platform/save_file.h"
#include "retro/retro_family.h"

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

extern "C" const RaFamily* ra_family_get(uint32_t host_abi);   // n64_family.cpp

namespace fs = std::filesystem;
typedef std::vector<uint8_t> Bytes;

namespace
{
constexpr size_t kSave = 0x8000;   // the cartridge's memory: family.c says what is in it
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
    bool mash = false, shakes = false;
    uint64_t pictures = 0, sound = 0, loud = 0, seen = 7, heard = 7;
    uint32_t rate = 0, w = 0, h = 0;
    std::vector<uint32_t> last;
    std::string log, notices;
    bool recorded = false;
    std::vector<std::string> record;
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
    if (s_hub.recorded)
    {
        // (field by field: what lies between them in a struct is anybody's)
        const n64core::CpuState s = n64core::Cpu();
        uint64_t registers = 7, picture = 7;
        for (uint64_t v : { s.pc, s.hi, s.lo, s.epc, (uint64_t)s.status, (uint64_t)s.cause, (uint64_t)s.fcr31 }) Sum(registers, &v, 8);
        Sum(registers, s.r, sizeof s.r);
        Sum(registers, s.f, sizeof s.f);
        Sum(picture, s_hub.last.data(), s_hub.last.size() * 4);
        char line[200];
        std::snprintf(line, sizeof line, "%llu instructions %llu registers %016llX picture %016llX sound %llu %016llX", (unsigned long long)s_hub.pictures,
                      (unsigned long long)n64core::Instructions(), (unsigned long long)registers, (unsigned long long)picture,
                      (unsigned long long)s_hub.sound, (unsigned long long)s_hub.heard);
        s_hub.record.push_back(line);
    }
    return RA_OK;
}
int Audio(const RaHost*, const RaAudioBlock* b)
{
    std::lock_guard g(s_hub.lock);
    s_hub.sound += b->frames;
    s_hub.rate = b->rate;
    for (uint32_t i = 0; i < b->frames * b->channels; i++) s_hub.loud += std::abs(((const int16_t*)b->samples)[i]) > 200;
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
int Rumble(const RaHost*, uint32_t port, uint16_t low, uint16_t)
{
    std::lock_guard g(s_hub.lock);
    if (!port) s_hub.shakes = low > 0;
    return RA_OK;
}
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
Bytes Game()
{
    Bytes b(0x4000);
    const auto put = [&](size_t at, uint32_t w) { for (int i = 0; i < 4; i++) b[at + (size_t)i] = (uint8_t)(w >> (24 - 8 * i)); };
    for (size_t i = 0; i < std::size(kHeader); i++) put(4 * i, kHeader[i]);
    for (size_t i = 0; i < std::size(kCode); i++) put(0x1000 + 4 * i, kCode[i]);
    return b;
}
Bytes Turned(Bytes b, size_t order)   // the byte orders of other copying devices: 1 .v64, 3 .n64
{
    const Bytes from = b;
    for (size_t i = 0; i < b.size(); i++) b[i] = from[i ^ order];
    return b;
}

struct Session
{
    ~Session()
    {
        if (thread.joinable()) Stop();
        RetroFamily_Close(game);
    }
    const RaFamily* family = ra_family_get(RA_FAMILY_ABI);
    RaGame* game = nullptr;
    std::thread thread;
    char error[512] = {};

    bool Open(const fs::path& install, const std::string& library = "")
    {
        const std::string dir = Utf8(install);
        RaGameInfo info{};
        info.struct_size = sizeof(info);
        info.game_id = "N6400000000";
        info.console = "n64";
        info.core = "core_n64";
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
unsigned Word(const Bytes& b, size_t at)
{
    return b.size() > at + 3 ? (unsigned)b[at] << 24 | (unsigned)b[at + 1] << 16 | (unsigned)b[at + 2] << 8 | b[at + 3] : 0xFFFFFFFFu;
}

void Family(const fs::path& root)
{
    s_hub.game = root / "Counter";
    const fs::path install = s_hub.game / "game", save = s_hub.game / "saves" / "Counter.sav";
    Write(install / kRetroGameFile, Game());
    const RaFamily* f = ra_family_get(RA_FAMILY_ABI);
    Check(f && !ra_family_get(RA_FAMILY_ABI + 1), "only this program's interface version");
    Check(f && !std::strcmp(f->id, "n64") && !std::strcmp(f->name, "Nintendo 64") && f->setting_count == 6, "its name and its settings");

    Session s;
    Check(s.Open(install), "opens a game file");
    s.Start();
    Check(WaitPictures(150), "pictures come");
    {
        std::lock_guard g(s_hub.lock);
        static const uint32_t bars[] = { 0, 0xFF0000, 0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF };
        bool right = s_hub.w == 640 && s_hub.h >= 240;
        for (uint32_t i = 0; i < 8 && right; i++)
            // (a graphics card fills up five bits of colour in another way: F8 instead of FF)
            for (int k = 0; k < 24; k += 8) right &= (bars[i] >> k & 255) == 0 ? (s_hub.Dot(i * 80 + 40, s_hub.h / 2) >> k & 255) == 0
                                                                              : (s_hub.Dot(i * 80 + 40, s_hub.h / 2) >> k & 255) >= 0xF8;
        Check(right, "the coloured bars");
        Check(s_hub.rate == 48000 && s_hub.sound > 150 * 700 && s_hub.loud > 20000, "sound comes with them");
        if (s_hub.sound <= 150 * 700 || s_hub.loud <= 20000) std::printf("  %llu pairs, %llu loud, %llu pictures\n", (unsigned long long)s_hub.sound, (unsigned long long)s_hub.loud, (unsigned long long)s_hub.pictures);
        s_hub.pad.connected = 1;
    }
    Check(Word(Read(save), 0) == 1 && Read(save).size() == kSave, "the save memory is written once it is quiet: the first start");
    // the pad's answer: A B Z Start, the direction pad, two bits, L R, C up, down, left, right; then the stick
    const auto press = [&](unsigned buttons, int lx, int ly, int rx, int ry, int lt, int rt, unsigned want, const char* what) {
        {
            std::lock_guard g(s_hub.lock);
            s_hub.pad.buttons = (decltype(s_hub.pad.buttons))buttons;
            s_hub.pad.lx = (decltype(s_hub.pad.lx))lx, s_hub.pad.ly = (decltype(s_hub.pad.ly))ly;
            s_hub.pad.rx = (decltype(s_hub.pad.rx))rx, s_hub.pad.ry = (decltype(s_hub.pad.ry))ry;
            s_hub.pad.lt = (decltype(s_hub.pad.lt))lt, s_hub.pad.rt = (decltype(s_hub.pad.rt))rt;
        }
        WaitPictures(160);   // (two rounds of the program, and the quiet before the file is written)
        const unsigned got = Word(Read(save), 4);
        Check(got >> 16 == want, what);
        if (got >> 16 != want) std::printf("  %08X, not %04X\n", got, want);
        return got;
    };
    press(0x1000 | 0x0010 | 0x0001 | 0x0008, 0, 0, 0, 0, 0, 0, 0x9900, "A, Start, up and right");
    press(0x4000 | 0x0002 | 0x0004 | 0x0100, 0, 0, 0, 0, 255, 0, 0x6620, "X is B, down and left, the left shoulder L, the left trigger Z");
    const auto shakes = [] { std::lock_guard g(s_hub.lock); return s_hub.shakes; };
    Check(shakes(), "and the pad shakes, as the program asks while Z is held");
    press(0x0200, 0, 0, 30000, 30000, 0, 0, 0x0019, "the right shoulder R, the right stick C up and right");
    Check(!shakes(), "and no longer");
    press(0x2000 | 0x8000, 0, 0, 0, 0, 0, 255, 0x0016, "B and Y are C down and left, the right trigger R");
    const unsigned stick = press(0, 32767, -32768, 0, 0, 0, 0, 0, "the stick alone") & 0xFFFF;
    Check((int8_t)(stick >> 8) > 50 && (int8_t)stick < -50, "right and down");
    s_hub.lock.lock(), s_hub.pad = {}, s_hub.lock.unlock();

    f->pause(s.game, 1);
    const uint64_t still = Pictures();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    Check(Pictures() <= still + 1 && f->state(s.game) == RA_STATE_PAUSED, "paused: no picture comes, but for one that had begun");
    f->pause(s.game, 0);
    Check(WaitPictures(3), "and goes on");
    f->reset(s.game);
    WaitPictures(120);
    s.Stop();
    Bytes now = Read(save);
    Check(now.size() == kSave && Word(now, 0) == 2, "reset starts the program again and keeps the save memory");
    Check(Has(s_hub.notices, "Playing without its compiled code: the game's code isn't built."), "the player hears that there is no compiled code");

    const auto play = [&](const fs::path& where) {
        Session again;
        if (!again.Open(where)) return std::printf("not opened: %s\n", again.error), false;
        again.Start();
        WaitPictures(120);
        again.Stop();
        return true;
    };
    Check(play(install) && Word(now = Read(save), 0) == 3 && now.size() == kSave, "the save is loaded");
    for (size_t order : { 1, 3 })
    {
        Write(install / kRetroGameFile, Turned(Game(), order));
        const unsigned before = Word(now, 0);
        Check(play(install) && Word(now = Read(save), 0) == before + 1, "a file in another byte order is the same game, with the same save");
    }
    s_hub.settings["n64.save"] = "none";
    s_hub.game = root / "Nothing";
    Write(s_hub.game / "game" / kRetroGameFile, Game());
    Check(play(s_hub.game / "game") && !fs::exists(s_hub.game / "saves" / "Nothing.sav"), "a cartridge without save memory leaves no file");
    s_hub.settings["n64.save"] = "5";
    s_hub.settings["n64.expansion_pak"] = "0";
    Check(play(s_hub.game / "game"), "and the settings are taken: flash, 4 MB");
    s_hub.settings.clear();

    // files that aren't games
    Session bad;
    const auto refused = [&](const char* name, const Bytes& file) {
        Write(root / name / kRetroGameFile, file);
        return !bad.Open(root / name) && Has(bad.error, "Nintendo 64 game");
    };
    Check(refused("Sevens", Bytes(0x10000, 7)), "a file that isn't one");
    Check(refused("Byte", Bytes(1, 0x80)), "one byte");
    Check(refused("Eighties", Bytes(0x10000, 0x80)), "a file full of the first byte");
    Bytes other = Game();
    other.resize(0x1000);
    Check(refused("Short", other), "a header without a program");
    other = Game();
    other[8] = 0x10;
    Check(refused("Nowhere", other), "a start outside the memory");
    Check(!bad.Open(root / "None") && Has(bad.error, "can't be read"), "no file at all");
    char title[21];
    n64_card_title(Game().data(), 0, title);
    Check(!std::strcmp(title, "FAMILY TEST") && n64_card_save(Game().data(), 0) == 3 && n64_card_order(Turned(Game(), 1).data(), 0x4000) == 1, "what the header says");
}

// The kind of save memory is a setting, and a wrong one never costs a save
void Kinds(const fs::path& root)
{
    s_hub.settings.clear();
    s_hub.pad = {};
    const auto play = [&](const char* name, const char* kind) {
        s_hub.game = root / name;
        Write(s_hub.game / "game" / kRetroGameFile, Game());
        s_hub.settings["n64.save"] = kind;
        s_hub.notices.clear();
        Environment("RECOMP_RETRO_FAST", "1");
        Environment("RECOMP_RETRO_PICTURES", "150");
        {
            Session s;
            if (!s.Open(s_hub.game / "game")) std::printf("not opened: %s\n", s.error);
            else s.family->start(s.game);
        }
        Environment("RECOMP_RETRO_FAST", "");
        Environment("RECOMP_RETRO_PICTURES", "");
    };
    constexpr unsigned kFlash = 0x464C5348, kSram = 0x5352414D;   // "FLSH", "SRAM": which one the program found
    static const struct { const char* kind; size_t size; unsigned found; } kinds[] = { { "3", 0x8000, kSram }, { "4", 0x18000, kSram }, { "5", 0x20000, kFlash }, { "6", 0x20000, kSram } };
    for (const auto& k : kinds)
    {
        const std::string name = std::string("Kind") + k.kind;
        const fs::path save = root / name / "saves" / (name + ".sav");
        play(name.c_str(), k.kind);
        Bytes b = Read(save);
        Check(b.size() == k.size && Word(b, 12) == k.found && Word(b, 0) == 1, "each kind of save memory is the one that is set, and is written to the file");
        play(name.c_str(), k.kind);
        Check(Word(b = Read(save), 0) == 2 && b.size() == k.size, "and is there again at the next start");
        if (Word(b, 0) != 2 || Word(b, 12) != k.found) std::printf("  kind %s: %zu bytes, %08X, start %u\n", k.kind, b.size(), Word(b, 12), Word(b, 0));
    }

    // a save of 128 KB, with five backups, and then the wrong kinds
    const fs::path saves = root / "Wrong" / "saves", save = saves / "Wrong.sav", backups = root / "Wrong" / "save_backups";
    Bytes big(0x20000);
    for (size_t i = 0; i < big.size(); i++) big[i] = (uint8_t)(i * 31 + i / 256);
    big[0] = big[1] = big[2] = 0, big[3] = 40;
    Write(save, big);
    for (int i = 1; i <= 5; i++) Write(backups / ("Wrong_2020010" + std::to_string(i) + "_120000.sav"), big);
    const auto whole = [&] {
        int n = 0;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(backups, ec)) n += Read(e.path()) == big;
        return n;
    };
    const fs::path aside = saves / "Wrong.sav.kept_131072_bytes";
    g_saveFileFailRename = +[](const fs::path&, const fs::path&) { return true; };
    play("Wrong", "3");
    g_saveFileFailRename = nullptr;
    Check(Read(save) == big && !fs::exists(aside) && whole() == 5 && Has(s_hub.notices, "nothing is saved this time"),
          "a save that doesn't fit and can't be put aside stays as it is");
    for (int start = 1; start <= 7; start++)
    {
        play("Wrong", "3");
        Check(Read(aside) == big && whole() == 5, "a save of another size is put aside whole, and its backups stay");
        Check(Has(s_hub.notices, "131072 bytes") == (start == 1) && Has(s_hub.notices, "Wrong.sav.kept_131072_bytes") == (start == 1), "the player hears it, once");
        Check(Read(save).size() == 0x8000 && Word(Read(save), 0) == (unsigned)start, "and the game keeps a save of its own meanwhile");
        // (backups are named by the second)
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    }
    const Bytes small = Read(save);
    play("Wrong", "4");
    Check(Read(aside) == big && Read(saves / "Wrong.sav.kept_32768_bytes") == small && Read(save).size() == 0x18000 && Word(Read(save), 0) == 1,
          "another wrong one: both wait");
    play("Wrong", "6");
    Bytes back = Read(save);
    Check(back.size() == big.size() && Word(back, 0) == 41 && std::equal(back.begin() + 0x8000, back.end(), big.begin() + 0x8000) && !fs::exists(aside)
              && Has(s_hub.notices, "is used again"), "with the right kind the save is there again");
    // one of the same size was copied in meanwhile: neither goes
    Write(aside, small);
    play("Wrong", "3");
    Check(Read(aside) == back && Read(saves / "Wrong.sav.kept_131072_bytes_2") == small && Word(Read(save), 0) == 8, "a file that is in the way is moved, not written over");
    play("Wrong", "none");
    Check(Read(aside) == back && Word(Read(save), 0) == 8, "without save memory nothing is touched");
    std::error_code ec;
    Check(std::distance(fs::directory_iterator(backups, ec), fs::directory_iterator()) > 5, "(the backups meant here are those that the kit makes)");
    s_hub.settings.clear();
}

struct Result
{
    uint64_t pictures, sound, seen;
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
    uint64_t last = 7;
    Sum(last, s_hub.last.data(), s_hub.last.size() * 4);
    return { s_hub.pictures, s_hub.sound, last, s_hub.log, s_hub.notices, status, Text(s_hub.game / kRetroMissedFile), Read(s_hub.game / "saves" / "Fast.sav") };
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
    const Result plain = Fast(root, Game(), "", 300), quick = Fast(root, Game(), N64_TEST_LIBRARY, 300);
    Check(plain.pictures == 300 && plain.seen == quick.seen && plain.sound > 200000 && plain.sound == quick.sound,
          "compiled code gives the same picture and as much sound as the interpreter");
    Check(plain.save.size() == kSave && plain.save == quick.save, "and the same save");
    // (a PC without Vulkan says that too: it isn't about the compiled code)
    Check(Has(plain.notices, "Playing without its compiled code") && !Has(quick.notices, "Playing without its compiled code"), "and nobody says it isn't used");
    Check(Share(quick.status) > 98, "nearly everything ran compiled");
    if (Share(quick.status) <= 98) std::printf("  %s\n%s", quick.status.c_str(), quick.log.c_str());
    Check(plain.status == "compiled 0.0 %", "without a library nothing");
    Bytes other = Game();
    other[0x3000] ^= 1; // (no code lies there)
    const Result foreign = Fast(root, other, N64_TEST_LIBRARY, 30);
    Check(foreign.pictures == 30 && Has(foreign.notices, "from another file") && foreign.status == "compiled 0.0 %", "another file's library isn't used");
    const Result old = Fast(root, Game(), N64_TEST_LIBRARY_OLD, 30);
    Check(old.pictures == 30 && Has(old.notices, "another version"), "nor another version's");
    s_hub.settings["n64.compiled"] = "0";
    const Result off = Fast(root, Game(), N64_TEST_LIBRARY, 100);
    Check(off.status == "compiled 0.0 %" && Has(off.notices, "settings ask"), "nor when the settings say so");
    s_hub.settings.clear();

    s_hub.game = root / "Rate";
    Write(s_hub.game / "game" / kRetroGameFile, Game());
    Session s;
    Check(s.Open(s_hub.game / "game", N64_TEST_LIBRARY), "opens with its library");
    s.Start();
    WaitPictures(20);
    s.family->reset(s.game);
    WaitPictures(60);   // (until the program has switched its picture on, pictures come at another rate)
    const auto t0 = std::chrono::steady_clock::now();
    const uint64_t from = Pictures();
    const auto heard = [] { std::lock_guard g(s_hub.lock); return s_hub.sound; };
    const uint64_t soundFrom = heard();
    std::this_thread::sleep_for(std::chrono::seconds(2));
    const double played = (double)(heard() - soundFrom) / std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const double seen = (double)(Pictures() - from) / std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    s.Stop();
    char status[128] = {};
    s.family->status(s.game, status, sizeof(status));
    Check(Share(status) > 98, "after a reset the compiled code is used as before");
    // (a busy PC may be slower, and after a stall the kit makes up for 100 ms at most: 6 pictures in these 2 seconds)
    Check(seen < 59.83 + 6, "and never more than its 59.8 pictures a second");
    Check(played < 48000 * 1.1, "nor the console's time faster than the clock on the wall");
    if (played >= 48000 * 1.1) std::printf("  %.0f pairs of sound a second\n", played);
    if (seen >= 59.83 + 6) std::printf("  %.1f a second\n", seen);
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
        old[0] = old[1] = old[2] = 0, old[3] = 9;
        Write(save, old);
        s_hub.notices.clear();
        Session s;
        Check(s.Open(s_hub.game / "game", compiled ? N64_TEST_LIBRARY : ""), "a game opens");
        g_saveFileFailClose = +[](const fs::path&) { return true; };
        s.Start();
        WaitPictures(120);
        Check(Read(save) == old, "a full disk: the old save stays whole");
        {
            std::lock_guard g(s_hub.lock);
            Check(Has(s_hub.notices, "The game's save couldn't be written."), "and that is said");
        }
        // room again
        g_saveFileFailClose = nullptr;
        s.Stop();
        const Bytes now = Read(save);
        Check(now.size() == old.size() && now[3] == 10 && now[kSave - 1] != 0x55, "with room again it is written after all");
    }
}

// Stopped or ended in the middle of it, again and again. Each time is a process of its own (EndedChild) that ends the way
// runtime/main.cpp does: as soon as start() is back. The game fills its memory with one number after the other: a save of two halves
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
    if (!s.Open(s_hub.game / "game", compiled ? N64_TEST_LIBRARY : "")) EndNow(3);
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
            int whole = 0, right = 0, ends = 0, before = 0;
            for (int i = 0; i < times; i++)
            {
                // (evenly filled before each start: what a stop left half filled and the next start's first fill would be two steps)
                Bytes start = Read(save);
                start.resize(kSave);
                std::fill(start.begin() + 4, start.end(), (uint8_t)0);
                Write(save, start);
                const int code = RunEnded(how, (int)(random() % 60000) * 2 + i % 2, compiled);
                ends += code == (how[0] == 'k' ? 9 : 0);
                const Bytes b = Read(save);
                // (a picture may end while the game fills its memory: one step from a number to the one before it is right, more isn't;
                // a reset may come in the middle of a fill, and the stop in the middle of the first one after it: two)
                int steps = 0;
                for (size_t k = 0x401; k < b.size(); k++) steps += b[k] != b[k - 1];
                whole += b.size() == kSave && steps <= (how[0] == 'r' ? 2 : 1);
                // every start counts itself in the save, a reset once more if the program still got to run after it
                const unsigned now = Word(b, 0);
                right += now == last + 1 || (how[0] == 'r' && now == last + 2);
                before += now == last;
                last = now;
            }
            std::printf("%s, %s %d times: %d ended as they should, the save %d times whole, %d times up to date and %d times the one before\n",
                        compiled ? "compiled" : "interpreted", how, times, ends, whole, right, before);
            Check(ends == times, "stopped or ended as it should be");
            Check(whole == times, "stopped or ended while playing and saving: the save is always whole");
            // (Stop waits two seconds at most for a save to be finished. A PC that is too busy for that keeps the save from before, whole)
            Check(right + (how[0] == 'k' ? 0 : before) == times && right > 0, "and this start is in it, or, after a stop, the save from before");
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
        Check(s.Open(s_hub.game / "game", compiled ? N64_TEST_LIBRARY : ""), "opens");
        s.Start();
        WaitPictures(5);
        {
            std::lock_guard g(s_hub.lock);
            s_hub.pad.connected = 1, s_hub.pad.buttons = 0x5000;   // A, and X for B
        }
        WaitPictures(200);
        const auto t0 = std::chrono::steady_clock::now();
        s.Stop();
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const Bytes b = Read(s_hub.game / "saves" / (compiled ? "HangsC.sav" : "HangsI.sav"));
        Check(took < 5 && Word(b, 4) >> 16 == 0xC000 && Word(b, 0) == 1, "a program that hangs is stopped, and its save written");
        if (took >= 5 || Word(b, 4) >> 16 != 0xC000) std::printf("  %.1f s, buttons %03X\n", took, Word(b, 4));
        s_hub.pad = {};
    }
}

int Play(int argc, char** argv)
{
    std::string file, library, missed, shot, record, against, pictures = "600";
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        if (a == "--mash") s_hub.mash = true;
        else if (a == "--play" && i + 1 < argc) file = argv[++i];
        else if (a == "--library" && i + 1 < argc) library = argv[++i];
        else if (a == "--pictures" && i + 1 < argc) pictures = argv[++i];
        else if (a == "--missed" && i + 1 < argc) missed = argv[++i];
        else if (a == "--set" && i + 1 < argc)
        {
            const std::string both = argv[++i];
            s_hub.settings["n64." + both.substr(0, both.find('='))] = both.substr(both.find('=') + 1);
        }
        else if (a == "--shot" && i + 1 < argc) shot = argv[++i];
        else if (a == "--record" && i + 1 < argc) record = argv[++i];
        else if (a == "--against" && i + 1 < argc) against = argv[++i];
        else
        {
            std::printf("what is %s? (the usage stands at the top of tools/n64_console_test/family_main.cpp)\n", argv[i]);
            return 2;
        }
    }
    const fs::path root = OwnFolder(u8"recomparch_n64_play_");
    s_hub.game = root / "Play";
    Write(s_hub.game / "game" / kRetroGameFile, Read(file));
    Environment("RECOMP_RETRO_FAST", "1");
    Environment("RECOMP_RETRO_PICTURES", pictures.c_str());
    s_hub.recorded = !record.empty() || !against.empty();
    bool ok, same = true;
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
            const Bytes save = Read(s_hub.game / "saves" / "Play.sav");
            uint64_t kept = 7;
            Sum(kept, save.data(), save.size());
            std::printf("%llu pictures %016llX, sound %llu %016llX loud %llu, save %zu %016llX\n%.0f a second, %zu lines in the list\n%s%s",
                        (unsigned long long)s_hub.pictures, (unsigned long long)s_hub.seen, (unsigned long long)s_hub.sound,
                        (unsigned long long)s_hub.heard, (unsigned long long)s_hub.loud, save.size(), (unsigned long long)kept,
                        (double)s_hub.pictures / took, (size_t)std::count(list.begin(), list.end(), '\n'), s_hub.log.c_str(), s_hub.notices.c_str());
            if (!missed.empty()) Write(missed, Bytes(list.begin(), list.end()));
            std::string lines;
            for (const std::string& line : s_hub.record) lines += line + "\n";
            if (!record.empty()) Write(record, Bytes(lines.begin(), lines.end()));
            if (!against.empty())
            {
                const std::string other = Text(against);
                size_t line = 0;   // (where the first line that differs begins)
                for (size_t i = 0; i < std::min(lines.size(), other.size()) && lines[i] == other[i]; i++)
                    if (lines[i] == '\n') line = i + 1;
                same = !lines.empty() && lines == other;
                if (same) std::printf("picture for picture the same as %s\n", against.c_str());
                else std::printf("DIFFERENT from %s, first here:\n  %s\n  %s\n", against.c_str(), lines.substr(line, lines.find('\n', line) - line).c_str(),
                                 other.size() > line ? other.substr(line, other.find('\n', line) - line).c_str() : "(nothing)");
            }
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
    return !ok ? 1 : same ? 0 : 3;
}
}   // namespace

int main(int argc, char** argv)
{
    if (argc == 5 && !std::strcmp(argv[1], "--ended")) return EndedChild(argv[2], std::atoi(argv[3]), argv[4][0] == '1');
    if (argc > 1) return Play(argc, argv);
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // (what was said isn't lost if the test itself falls over)
    // (a folder with letters no single Windows code page has, as in a player's name)
    const fs::path root = OwnFolder(u8"recomparch_n64_family_test_é_ñ_ポ_");
    Ended(root);
    Hangs(root);
    Family(root);
    Kinds(root);
    Library(root);
    FullDisk(root);
    fs::remove_all(root);
    std::printf(s_failed ? "%d of %d checks FAILED\n" : "all Nintendo 64 family tests passed (%d of %d failed)\n", s_failed, s_checks);
    return s_failed != 0;
}
