// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_md_family_test: the Genesis family as the hub drives it, with a made-up hub: opening a
// game file, pictures and sound, buttons, settings, saves and their backups, pause, reset and stop,
// the list of missed code, files that aren't games, which game libraries are used (test_library.c).
//
// With a program of the player's own, for looking at it (nothing here is needed to play):
//   --play <game.md> [--library <file>] [--pictures N] [--shot <file.ppm>] [--missed <file>]
//       runs it through the family as fast as it goes; --missed: keeps the list of missed code
//   --compare <game.md> --library <file> [--pictures N] [--seed N] [--shot <file.ppm>] [--shot-at N]
//             [--pads "<picture> <hex buttons>;..."] [--peek <hex work RAM address>,...]
//       interpreted and compiled, with the same made-up button presses: every picture, the sound and
//       the work RAM have to be equal, and the number of instructions
#include "retro_sega/md_family.h"
#include "retro_sega/sega_console.h"
#include "retro_sega/sega_library.h"
#include "retro/retro_family.h"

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

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "genesis_rom.inc"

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

int Path(const RaHost*, RaPathKind kind, char* out, size_t n)
{
    fs::path p = s_hub.game;
    if (kind == RA_PATH_SAVES) p /= "saves";
    fs::create_directories(p);
    std::snprintf(out, n, "%s", p.string().c_str());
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
const RaHost s_madeUpHost = MakeHost();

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

// A small program of ours: counts its starts in the cartridge's kept memory, plays a tone, and shows the
// buttons of the first pad as the background's colour.
std::vector<uint8_t> CounterGame()
{
    std::vector<uint8_t> rom(0x400, 0);
    const auto put = [&](size_t at, std::initializer_list<int> words) {
        for (const int w : words) rom[at] = (uint8_t)(w >> 8), rom[at + 1] = (uint8_t)w, at += 2;
        return at;
    };
    put(0, { 0x00FF, 0xFE00, 0x0000, 0x0200 });
    for (size_t v = 8; v < 0x100; v += 4) put(v, { 0x0000, 0x0300 });
    std::memcpy(&rom[0x100], "SEGA GENESIS    ", 16);
    std::memcpy(&rom[0x150], "COUNTER", 7);
    put(0x1A0, { 0, 0, 0, 0x03FF, 0x00FF, 0, 0x00FF, 0xFFFF });
    std::memcpy(&rom[0x1B0], "RA", 2);
    put(0x1B2, { 0xF820, 0x0020, 0x0001, 0x0020, 0x3FFF });   // 8 KB on the odd addresses
    std::memcpy(&rom[0x1F0], "JUE", 3);
    put(0x300, { 0x4E73 });                                   // rte
    put(0x200, {
        0x5239, 0x0020, 0x0001,                               // addq.b #1,$200001: count this start
        0x33FC, 0x8004, 0x00C0, 0x0004,                       // the picture on, 320 wide, colour 0 behind it
        0x33FC, 0x8144, 0x00C0, 0x0004,
        0x33FC, 0x8C81, 0x00C0, 0x0004,
        0x33FC, 0x8700, 0x00C0, 0x0004,
        0x13FC, 0x008F, 0x00C0, 0x0011,                       // a steady tone
        0x13FC, 0x000F, 0x00C0, 0x0011,
        0x13FC, 0x0090, 0x00C0, 0x0011,
        0x13FC, 0x0040, 0x00A1, 0x0009,
        0x13FC, 0x0040, 0x00A1, 0x0003,
        0x7000,                                               // loop: read the pad (C B Right Left Down Up)
        0x1039, 0x00A1, 0x0003,
        0x4600,                                               // not.b d0
        0x0200, 0x003F,
        0x13C0, 0x0020, 0x0003,                               // move.b d0,$200003
        0x23FC, 0xC000, 0x0000, 0x00C0, 0x0004,
        0x33C0, 0x00C0, 0x0000,                               // the colour
        0x60DA,
    });
    return rom;
}

struct Session
{
    RaGame* game = nullptr;
    std::thread thread;
    char error[512] = {};
    const RaFamily* family = Md_Family(RA_FAMILY_ABI);

    bool Open(const fs::path& install, const std::string& library = "")
    {
        static std::string dir, lib;
        dir = install.string();
        lib = library;
        RaGameInfo info{};
        info.struct_size = sizeof(info);
        info.game_id = "MD00000000";
        info.console = "md";
        info.core = "core_md";
        info.install_dir = dir.c_str();
        info.game_code_lib = lib.c_str();
        if (!family->probe(&s_madeUpHost, &info)) return false;
        Close();   // (a session opened again: the game before goes first)
        game = family->open(&s_madeUpHost, &info, error, sizeof(error));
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
    const fs::path root = fs::temp_directory_path() / "recomparch_md_family_test";
    fs::remove_all(root);
    s_hub.game = root / "Counter";
    const fs::path install = s_hub.game / "game" / "MD00000000", save = s_hub.game / "saves" / "Counter.sav";
    Write(install / kRetroGameFile, CounterGame());

    const RaFamily* f = Md_Family(RA_FAMILY_ABI);
    Check(f && !Md_Family(RA_FAMILY_ABI + 1), "only this program's interface version");
    RaGameInfo other{};
    other.core = "core_gb";
    Check(f && !f->probe(&s_madeUpHost, &other), "another console's game isn't its own");

    Session s;
    Check(s.Open(install), "opens a game file");
    if (!s.game) { std::printf("%s\n", s.error); return; }
    Check(f->state(s.game) == RA_STATE_STARTING, "open doesn't run it");
    const auto t0 = std::chrono::steady_clock::now();
    s.Start();
    Check(WaitPictures(60), "pictures come");
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    Check(took > 0.8, "at the console's speed, not faster");
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.w == 320 && s_hub.h == 224 && s_hub.rate == 53267, "the picture's size and the sound's rate");
        Check(s_hub.sound > 45000 && s_hub.loud > 10000, "sound comes with them");
        Check(s_hub.last[0] == 0xFF000000u, "nothing held: black");
        s_hub.pad.connected = 1;
        s_hub.pad.buttons = 0x1000 | 0x2000 | 0x0008;   // A (its B), B (its C), right
    }
    WaitPictures(5);
    {
        std::lock_guard g(s_hub.lock);
        const uint32_t p = s_hub.last[0];
        Check((p >> 16 & 255) > 100 && (p >> 8 & 255) > 20 && (p & 255) == 0, "buttons reach the game");
    }
    f->pause(s.game, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    const uint64_t held = Pictures();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    Check(Pictures() == held && f->state(s.game) == RA_STATE_PAUSED, "pause holds it");
    f->pause(s.game, 0);
    Check(WaitPictures(40), "and lets it go on");
    const std::vector<uint8_t> first = Read(save);
    Check(first.size() == 0x4000 && first[3] == 0x38, "the save is written while playing, once it is quiet");
    f->reset(s.game);
    WaitPictures(5);
    s.Stop();
    Check(first.size() > 1 && Read(save)[1] == (uint8_t)(first[1] + 1), "reset starts the program again and keeps the cartridge's memory");
    const std::vector<uint8_t> missed = Read(s_hub.game / kRetroMissedFile);
    Check(std::string(missed.begin(), missed.end()).find("m68k rom 200 0") != std::string::npos, "code that wasn't compiled is noted");
    Check(!fs::exists(s_hub.game / "save_backups"), "no backup of a save there wasn't");

    s_hub.settings["md.region"] = "eu";
    Session again;
    Check(again.Open(install), "opens again");
    const auto t1 = std::chrono::steady_clock::now();
    again.Start();
    Check(WaitPictures(50), "pictures again");
    Check(std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count() > 0.9, "a European console: 50 a second");
    again.Stop();
    s_hub.settings.clear();
    Check(first.size() > 1 && Read(save)[1] == (uint8_t)(first[1] + 2), "the save is loaded");
    size_t backups = 0;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(s_hub.game / "save_backups", ec)) backups += Read(e.path())[1] == (uint8_t)(first[1] + 1);
    Check(backups == 1, "the save before this session is backed up, once");

    // files that aren't games
    Session bad;
    Write(root / "Bad" / kRetroGameFile, std::vector<uint8_t>(20, 7));
    Check(!bad.Open(root / "Bad") && std::strstr(bad.error, "size"), "a file too small to be a game");
    Check(!bad.Open(root / "None") && std::strstr(bad.error, "can't be read"), "no file at all");
    std::vector<uint8_t> wide = CounterGame();
    std::memcpy(&wide[0x100], "SEGA 32X        ", 16);
    Write(root / "Wide" / kRetroGameFile, wide);
    Check(!bad.Open(root / "Wide") && std::strstr(bad.error, "32X"), "a 32X game says that it isn't supported");
    Write(root / "Odd" / kRetroGameFile, std::vector<uint8_t>(0x4321, 0xFF));
    Session odd;
    Check(odd.Open(root / "Odd"), "a file of an odd size full of nothing opens");
    odd.Start();
    WaitPictures(3);
    odd.Stop();
    // freeing: a stopped game, and one that never ran (the address checker sees a bad free, the leak checker one left over)
    odd.Close();
    Session idle;
    Check(idle.Open(install), "opens a game that won't be started");
    idle.Close();
    Check(!odd.game && !idle.game, "a stopped game and one that never ran are freed");
    // one session opened twice in a row: the first game goes (the leak checker sees it if not), the second plays
    Session twice;
    bool both = twice.Open(install) && twice.Open(install);
    if (both)
    {
        twice.Start();
        both = WaitPictures(5);
        twice.Stop();
    }
    Check(both, "the same session opens a game twice, and the second plays");
    twice.Close();
    fs::remove_all(root);
}

// BlastEm gives up in the middle of a picture (asked for from inside: probes.c says why): the player hears it once
extern "C" void blastem_fatal_error(char* format, ...);
void GivesUp()
{
    const fs::path root = fs::temp_directory_path() / "recomparch_md_family_test3";
    fs::remove_all(root);
    s_hub.game = root;
    s_hub.log.clear();
    Write(root / kRetroGameFile, CounterGame());
    Session s;
    Check(s.Open(root), "opens the counter game");
    static char made_up[] = "made up by the test";
    sega_cpu_on_missed([](void*, int, uint32_t) { blastem_fatal_error(made_up); }, nullptr);
    s.Start();
    Check(WaitPictures(5), "the hub goes on");
    s.Stop();
    size_t said = 0;
    for (size_t p = 0; (p = s_hub.log.find("The game has stopped", p)) != std::string::npos; p++) said++;
    Check(said == 1 && s_hub.log.find("made up by the test") != std::string::npos, "a game that stops says so, once");
    fs::remove_all(root);
}

// The test program (genesis.s) through the family: both processors' missed code is noted
void Notes()
{
    const fs::path root = fs::temp_directory_path() / "recomparch_md_family_test2";
    fs::remove_all(root);
    s_hub.game = root;
    s_hub.pad = {};
    Write(root / kRetroGameFile, std::vector<uint8_t>(genesis_rom, genesis_rom + sizeof(genesis_rom)));
    Session s;
    Check(s.Open(root), "opens the test program");
    s.Start();
    WaitPictures(30);
    s.Stop();
    const std::vector<uint8_t> missed = Read(root / kRetroMissedFile);
    const std::string text(missed.begin(), missed.end());
    Check(text.find("\nm68k rom ") != std::string::npos, "68000 code is noted");
    const size_t z80 = text.find("\nz80 ram 0 0 0 ");
    Check(z80 != std::string::npos && text.find('\n', z80 + 1) - z80 == 15 + 0x4000, "and the sound memory, whole");
    fs::remove_all(root);
}

// The CRC-32 a game's library names its file by (zlib's, as md_recomp.py writes it)
uint32_t Crc32(const std::vector<uint8_t>& data)
{
    uint32_t crc = ~0u;
    for (const uint8_t b : data)
    {
        crc ^= b;
        for (int i = 0; i < 8; i++) crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

// A game's library is used only when it was made by this program version from this very file
// (md_family.cpp's checks); otherwise the game is played interpreted and the player is told why.
// The library is recomparch_md_test_library (test_library.c): no code, it says what the test tells it.
void Library()
{
    const fs::path root = fs::temp_directory_path() / "recomparch_md_family_test4";
    fs::remove_all(root);
    s_hub.game = root;
    s_hub.pad = {};
    const std::vector<uint8_t> rom = CounterGame();
    Write(root / kRetroGameFile, rom);
    // the same file the family loads (Windows: with backslashes, the way the family's path has them)
    const std::string file = fs::path(MD_TEST_LIBRARY).make_preferred().string();
    using Claim = void (*)(uint32_t abi, uint32_t size, uint32_t crc32);
#ifdef _WIN32
    const HMODULE lib = LoadLibraryA(file.c_str());
    const Claim claim = lib ? (Claim)(void*)GetProcAddress(lib, "md_test_library_claim") : nullptr;
#else
    void* lib = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
    const Claim claim = lib ? (Claim)dlsym(lib, "md_test_library_claim") : nullptr;
#endif
    Check(claim != nullptr, "the test's library loads");
    if (!claim) return;
    const uint32_t size = (uint32_t)rom.size(), crc = Crc32(rom);
    struct Case
    {
        uint32_t abi, size, crc;
        const char* note;   // nullptr: used, no note
        const char* what;
    };
    const Case cases[] = {
        { SEGA_LIBRARY_ABI, size, crc, nullptr, "a library made from this file is used" },
        { SEGA_LIBRARY_ABI + 1, size, crc, "made by another version", "one of another program version isn't" },
        { SEGA_LIBRARY_ABI, size + 2, crc, "made from another file", "nor one made from a file of another size" },
        { SEGA_LIBRARY_ABI, size, crc ^ 1, "made from another file", "nor one made from another file of the same size" },
    };
    for (const Case& c : cases)
    {
        claim(c.abi, c.size, c.crc);
        {
            std::lock_guard g(s_hub.lock);
            s_hub.log.clear();
        }
        Session s;
        bool ok = s.Open(root, file);
        std::string log;
        {
            std::lock_guard g(s_hub.lock);
            log = s_hub.log;
        }
        const bool interpreted = log.find("interpreted: ") != std::string::npos;
        ok = ok && (c.note ? interpreted && log.find(c.note) != std::string::npos : !interpreted);
        if (ok)   // (and the game plays either way)
        {
            s.Start();
            ok = WaitPictures(5);
            s.Stop();
        }
        if (!ok) std::printf("  log: %s\n", log.c_str());
        Check(ok, c.what);
    }
#ifdef _WIN32
    FreeLibrary(lib);
#else
    dlclose(lib);
#endif
    fs::remove_all(root);
}

void Shot(const char* path, const uint32_t* pixels, uint32_t w, uint32_t h, uint32_t pitch)
{
    std::ofstream f(path, std::ios::binary);
    f << "P6 " << w << " " << h << " 255\n";
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
        {
            const uint32_t p = pixels[y * pitch + x];
            f << (char)(p >> 16) << (char)(p >> 8) << (char)p;
        }
}

int Play(const char* file, const char* library, int pictures, const char* shot, const char* missed)
{
    const fs::path dir = fs::temp_directory_path() / "recomparch_md_play";
    fs::remove_all(dir);
    s_hub.game = dir;
    Write(dir / kRetroGameFile, Read(file));
    if (missed && fs::exists(missed)) fs::copy_file(missed, dir / kRetroMissedFile);
#ifdef _WIN32
    _putenv_s("RECOMP_RETRO_FAST", "1");
#else
    setenv("RECOMP_RETRO_FAST", "1", 1);
#endif
    Session s;
    if (!s.Open(dir, library)) { std::printf("%s\n", s.error); return 1; }
    s.Start();
    while ((int)Pictures() < pictures) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    s.Stop();
    std::printf("%s%llu pictures, %u sound pairs, %llu of them loud\n", s_hub.log.c_str(), (unsigned long long)s_hub.pictures,
                (unsigned)s_hub.sound, (unsigned long long)s_hub.loud);
    if (shot) Shot(shot, s_hub.last.data(), s_hub.w, s_hub.h, s_hub.w);
    std::error_code ec;
    if (missed) fs::copy_file(dir / kRetroMissedFile, missed, fs::copy_options::overwrite_existing, ec);
    fs::remove_all(dir);
    return 0;
}

uint64_t Mix(uint64_t h, const void* data, size_t n)
{
    const uint8_t* p = (const uint8_t*)data;
    while (n--) h = (h ^ *p++) * 1099511628211ull;
    return h;
}
struct Seen
{
    uint64_t picture, sound, memory;
    bool operator==(const Seen&) const = default;
};

// The made-up player: Start now and then, else a direction and a button for a while
uint16_t Pressed(uint32_t frame, uint32_t seed)
{
    uint32_t r = (frame / 12 + 1) * 2654435761u ^ seed * 40503u;
    r ^= r >> 15, r *= 2246822519u, r ^= r >> 13;
    if (frame < 60) return 0;
    if (r % 7 == 0) return SEGA_START;
    return (uint16_t)((1u << (r >> 4 & 3)) | (r >> 8 & 1 ? 1u << (4 + (r >> 9) % 3) : 0u));
}

// --pads "<picture> <hex buttons>;...": a written player instead of the made-up one (buttons held from that picture on)
std::vector<std::pair<uint32_t, uint16_t>> s_pads;
// --peek <hex address>,...: words of the work RAM printed every 60 pictures, to see where a game is without its pictures
std::vector<uint32_t> s_peek;

uint16_t Buttons(uint32_t frame, uint32_t seed)
{
    if (s_pads.empty()) return Pressed(frame, seed);
    uint16_t held = 0;
    for (const auto& [at, b] : s_pads)
        if (at <= frame) held = b;
    return held;
}

void Peek(int run, int picture)
{
    if (s_peek.empty() || picture % 60) return;
    std::printf("%s %5d:", run ? "compiled" : "interpreted", picture);
    for (uint32_t a : s_peek) std::printf(" %04X=%04X", a, sega_work_ram()[(a & 0xFFFF) / 2]);
    std::printf("\n");
}

int Compare(const char* file, const char* library, int pictures, uint32_t seed, const char* shot, int shotAt)
{
    const std::vector<uint8_t> rom = Read(file);
    char error[256];
#ifdef _WIN32
    const HMODULE lib = LoadLibraryA(library);
    const auto get = lib ? (SegaGetGame)(void*)GetProcAddress(lib, SEGA_LIBRARY_EXPORT) : nullptr;
#else
    void* lib = dlopen(library, RTLD_NOW | RTLD_LOCAL);
    const auto get = lib ? (SegaGetGame)dlsym(lib, SEGA_LIBRARY_EXPORT) : nullptr;
#endif
    const SegaGame* code = get ? get(SEGA_LIBRARY_ABI, &sega_host_table) : nullptr;
    if (!code) { std::printf("the library can't be used\n"); return 1; }
    std::vector<Seen> first;
    uint64_t total[2][2] = {};
    int wrong = 0, where = -1;
    for (int run = 0; run < 2; run++)
    {
        sega_m68k_use_blocks(run ? code->m68k : nullptr, run ? code->m68k_count : 0);
        sega_z80_use_blocks(run ? code->z80 : nullptr, run ? code->z80_count : 0);
        std::memset(&sega_cpu_counts, 0, sizeof(sega_cpu_counts));
        if (!sega_open(rom.data(), (uint32_t)rom.size(), nullptr, error, sizeof(error))) { std::printf("%s\n", error); return 1; }
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < pictures; i++)
        {
            const uint16_t pads[SEGA_PADS] = { Buttons((uint32_t)i, seed), 0 };
            sega_run(pads);
            Peek(run, i);
            const SegaPicture p = sega_picture();
            size_t pairs = 0;
            const int16_t* sound = sega_sound(&pairs);
            Seen now = { Mix(p.width, &p.height, 4), Mix(1, sound, pairs * 4), Mix(1, sega_work_ram(), 0x10000) };
            for (uint32_t y = 0; y < p.height; y++) now.picture = Mix(now.picture, p.pixels + (size_t)y * p.pitch, p.width * 4);
            if (!run) first.push_back(now);
            else if (!(now == first[(size_t)i]) && !wrong++) where = i;
            if (run && shot && i == (shotAt < 0 ? pictures - 1 : shotAt)) Shot(shot, p.pixels, p.width, p.height, p.pitch);
        }
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const SegaCpuCounts& c = sega_cpu_counts;
        const uint64_t compiled[2] = { sega_m68k_compiled(), sega_z80_compiled() };
        total[run][0] = compiled[0] + c.m68k_interpreted;
        total[run][1] = compiled[1] + c.z80_interpreted;
        const char* hang = "";
        const uint32_t hangs = sega_hang_count(&hang);
        std::printf("%s: %.1f s; 68000 %llu instructions, %.2f %% compiled, %.2f %% missed; Z80 %llu, %.2f %% compiled, %.2f %% missed; %u hangs %s\n",
                    run ? "compiled" : "interpreted", took, (unsigned long long)total[run][0],
                    100.0 * (double)compiled[0] / (double)std::max<uint64_t>(total[run][0], 1),
                    100.0 * (double)(c.m68k_missed_rom + c.m68k_missed_ram) / (double)std::max<uint64_t>(total[run][0], 1),
                    (unsigned long long)total[run][1], 100.0 * (double)compiled[1] / (double)std::max<uint64_t>(total[run][1], 1),
                    100.0 * (double)c.z80_missed / (double)std::max<uint64_t>(total[run][1], 1), hangs, hangs ? hang : "");
        sega_close();
    }
    size_t kinds = 0;   // (a program that shows one still picture proves little)
    {
        std::vector<uint64_t> p;
        for (const Seen& s : first) p.push_back(s.picture);
        std::sort(p.begin(), p.end());
        kinds = (size_t)(std::unique(p.begin(), p.end()) - p.begin());
    }
    const bool counts = total[0][0] == total[1][0] && total[0][1] == total[1][1];
    std::printf("%d of %d pictures, their sound and memory differ%s; %zu different pictures; instruction counts %s\n", wrong, pictures,
                wrong ? (", first " + std::to_string(where)).c_str() : "", kinds, counts ? "equal" : "DIFFER");
    return wrong || !counts;
}
}   // namespace

int main(int argc, char** argv)
{
    const char *play = nullptr, *compare = nullptr, *library = "", *shot = nullptr, *missed = nullptr;
    int pictures = 600, seed = 1, shotAt = -1;
    for (int i = 1; i + 1 < argc; i += 2)
    {
        const std::string a = argv[i];
        const char* v = argv[i + 1];
        if (a == "--play") play = v;
        else if (a == "--compare") compare = v;
        else if (a == "--library") library = v;
        else if (a == "--pictures") pictures = std::atoi(v);
        else if (a == "--shot") shot = v;
        else if (a == "--shot-at") shotAt = std::atoi(v);
        else if (a == "--seed") seed = std::atoi(v);
        else if (a == "--missed") missed = v;
        else if (a == "--pads")   // "<picture> <hex>;<picture> <hex>;..."
            for (std::string rest = v; !rest.empty();)
            {
                const size_t end = rest.find(';');
                const std::string one = rest.substr(0, end);
                const size_t space = one.find(' ');
                if (space != std::string::npos)
                    s_pads.emplace_back((uint32_t)std::strtoul(one.c_str(), nullptr, 10),
                                        (uint16_t)std::strtoul(one.c_str() + space + 1, nullptr, 16));
                rest = end == std::string::npos ? "" : rest.substr(end + 1);
            }
        else if (a == "--peek")   // "<hex>,<hex>,..."
            for (const char* p = v; *p;)
            {
                char* next = nullptr;
                s_peek.push_back((uint32_t)std::strtoul(p, &next, 16));
                if (next == p) break;
                p = *next == ',' ? next + 1 : next;
            }
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // (what failed is seen also when the program stops)
    if (play) return Play(play, library, pictures, shot, missed);
    if (compare) return Compare(compare, library, pictures, (uint32_t)seed, shot, shotAt);
    Family();
    Notes();
    GivesUp();
    Library();
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
