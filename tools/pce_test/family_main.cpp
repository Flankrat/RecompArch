// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_pce_family_test: the TurboGrafx-16's library (recomparch_pce) as the hub drives it, with a made-up hub: opening a game
// file, with and without its compiled code, pictures and sound coming out, pads and settings going in, the backup memory in the save
// file, pause and reset, the list of missed code, files that aren't cards; on Linux also a full disk, and a program that is
// ended at 25 different moments while it saves in every picture; which console a card gets, and a program that waits for its
// picture chip for ever. The programs are ours (make_tests.py). What the kit does for every
// console (backups, saves that can't be read) is tested with the Game Boy's.
// Usage: recomparch_pce_family_test [--play <game.pce> [--library <file>] [--pictures N]]
//   --play: runs one game file as fast as it goes and prints check numbers of what came out
#include "family/family.h"
#include "made_for.h"
#include "retro_mesen/pce_console.h"
#include "retro_mesen/pce_machine.h"
#include "pce_test_programs.inc"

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
#include <process.h>
#include <windows.h>
#else
#include <csignal>
#include <dlfcn.h>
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
    RaPad pad[4] = {};
    uint64_t pictures = 0, sound = 0, loud = 0, sum = 7;
    uint32_t rate = 0, w = 0, h = 0, point = 0;
    float aspect = 0;
    std::string log;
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
    if (it != s_hub.settings.end()) return it->second.c_str();
    for (const RaSetting& s : kRaPceSettings)
        if (std::string("pce.") + s.key == key) return s.def;
    return nullptr;
}
int Present(const RaHost*, const RaFrame* f)
{
    std::lock_guard g(s_hub.lock);
    s_hub.pictures++;
    s_hub.w = f->width, s_hub.h = f->height, s_hub.aspect = f->aspect;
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
    if (port > 3) return RA_ERR_ARGS;
    *out = s_hub.pad[port];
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

// The family, out of its library
const RaFamily* Family_Get(uint32_t abi)
{
#ifdef _WIN32
    static const HMODULE lib = LoadLibraryA(PCE_TEST_FAMILY);
    static const auto get = lib ? (RaFamilyGetFn)(void*)GetProcAddress(lib, RA_FAMILY_GET_NAME) : nullptr;
#else
    static void* const lib = dlopen(PCE_TEST_FAMILY, RTLD_NOW | RTLD_LOCAL);
    static const auto get = lib ? (RaFamilyGetFn)dlsym(lib, RA_FAMILY_GET_NAME) : nullptr;
#endif
    if (!get)
    {
        std::printf("the console's library can't be loaded: %s\n", PCE_TEST_FAMILY);
        std::exit(1);
    }
    return get(abi);
}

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
Bytes Game() { return Bytes(std::begin(show_card), std::end(show_card)); }
Bytes BusyGame() // INC 4013 at every turn, instead of a BIT
{
    Bytes g = Game();
    g[show_busy] = 0xEE;
    return g;
}

struct Session
{
    RaGame* game = nullptr;
    std::thread thread;
    char error[512] = {};
    const RaFamily* family = Family_Get(RA_FAMILY_ABI);

    bool Open(const fs::path& install, const std::string& library = "")
    {
        const std::string dir = Utf8(install), file = Utf8(install / kRetroGameFile);
        RaGameInfo info{};
        info.struct_size = sizeof(info);
        info.game_id = "PCE00000000";
        info.console = "pce";
        info.core = "core_pce";
        info.install_dir = dir.c_str();
        info.disc_image = file.c_str();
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
    // (the family's library has a C library of its own, which copies the process's variables when it is loaded)
    _putenv_s(name, value);
    SetEnvironmentVariableA(name, value);
#else
    setenv(name, value, 1);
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
    for (int i = 0; i < 12000 && Pictures() < want; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return Pictures() >= want;
}
double Share(const char* what) // the last line that says who ran the code
{
    std::lock_guard g(s_hub.lock);
    const size_t at = s_hub.log.rfind("instructions: ");
    double compiled = -1, rom = -1, ram = -1, events = -1;
    if (at != std::string::npos)
        std::sscanf(s_hub.log.c_str() + at, "instructions: %lf %% compiled, %lf %% interpreted from the cartridge, %lf %% from RAM, %lf %% at events", &compiled,
                    &rom, &ram, &events);
    return !std::strcmp(what, "compiled") ? compiled : !std::strcmp(what, "rom") ? rom : compiled + rom + ram + events;
}

void Family(const fs::path& root)
{
    s_hub.game = root / "Counter";
    const fs::path install = s_hub.game / "game", save = s_hub.game / "saves" / "Counter.sav";
    Write(install / kRetroGameFile, Game());
    const RaFamily* f = Family_Get(RA_FAMILY_ABI);
    Check(f && !Family_Get(RA_FAMILY_ABI + 1), "only this program's interface version");
    Check(f->setting_count == RA_PCE_SETTING_COUNT && !std::strcmp(f->id, kLibraryConsole_pce.rom.family), "the row in the hub and the library agree");

    Session s;
    Check(s.Open(install), "opens a game file");
    s.Start();
    Check(WaitPictures(60), "pictures come");
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.w == 256 && s_hub.h == 232 && s_hub.rate == PCE_SOUND_RATE, "the picture's size, its edges hidden, and the sound's rate");
        Check(s_hub.aspect > 1.25f && s_hub.aspect < 1.27f, "a television's shape");
        Check(s_hub.sound > 80000 && s_hub.loud > 40000, "sound comes with them");
        s_hub.pad[0].connected = s_hub.pad[1].connected = 1;
        s_hub.pad[0].buttons = 0x2000 | 0x0010 | 0x0008; // B, Start, right
        s_hub.pad[1].buttons = 0x1000 | 0x0004 | 0x0008; // A, left and right at once
        s_hub.pad[1].ly = 30000;
        s_hub.settings["pce.edges"] = "1";
    }
    f->apply_settings(s.game);
    WaitPictures(45);
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.w == 292 && s_hub.h == 242, "the edges shown, while playing");
    }
    Bytes kept = Read(save);
    Check(kept.size() == PCE_KEPT_SIZE && !std::memcmp(kept.data(), "HUBM", 4) && kept[0x10] == 1, "the backup memory is written once it is quiet: the first start");
    Check(kept.size() > 0x12 && kept[0x11] == (PCE_I | PCE_RUN | PCE_RIGHT) && kept[0x12] == (PCE_II | PCE_UP), "both pads reach the game, never left with right");
    f->pause(s.game, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const uint64_t held = Pictures();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    Check(Pictures() == held && f->state(s.game) == RA_STATE_PAUSED, "paused");
    f->pause(s.game, 0);
    Check(WaitPictures(5), "and on again");
    f->reset(s.game);
    WaitPictures(5);
    s.Stop();
    kept = Read(save);
    Check(kept.size() == PCE_KEPT_SIZE && kept[0x10] == 2, "reset starts the program again and keeps the memory");
    Check(Share("compiled") == 0 && Share("rom") > 50 && Share("all") > 99.9 && Share("all") < 100.1, "the shares of compiled and interpreted code");
    const Bytes list = Read(s_hub.game / "missed_code.txt");
    Check(std::string(list.begin(), list.end()).find("pce rom 2000 4\n") != std::string::npos, "code that wasn't compiled is noted");

    // the same with its compiled code
    Session again;
    s_hub.log.clear();
    Check(again.Open(install, PCE_TEST_GAME), "opens again");
    again.Start();
    WaitPictures(30);
    again.Stop();
    Check(Read(save)[0x10] == 3, "the save is loaded");
    Check(Share("compiled") > 97, "compiled code runs");
    Check(s_hub.log.find("interpreted: ") == std::string::npos, "without a word about interpreting");
    s_hub.log.clear();
    s_hub.settings["pce.compiled"] = "0";
    Session off;
    Check(off.Open(install, PCE_TEST_GAME), "with the compiled code switched off");
    off.Start();
    WaitPictures(5);
    off.Stop();
    Check(Share("compiled") == 0 && s_hub.log.find("its settings ask for") != std::string::npos, "it is interpreted, and says so");
    s_hub.settings.clear();
    Write(root / "Other" / kRetroGameFile, BusyGame());
    s_hub.log.clear();
    Session other;
    Check(other.Open(root / "Other", PCE_TEST_GAME) && s_hub.log.find("made from another file") != std::string::npos, "another game's code isn't used");
    other.Start(), other.Stop();

    // files that aren't games
    Session bad;
    Write(root / "Bad" / kRetroGameFile, Bytes(20000, 7));
    Check(!bad.Open(root / "Bad") && std::strstr(bad.error, "isn't a TurboGrafx-16"), "a file that isn't one");
    Check(!bad.Open(root / "None") && std::strstr(bad.error, "can't be read"), "no file at all");
}

int Said(const char* what)
{
    std::lock_guard g(s_hub.lock);
    int n = 0;
    for (size_t at = 0; (at = s_hub.log.find(what, at)) != std::string::npos; at++) n++;
    return n;
}

// Which console a card gets: the program notes in its save which one it runs on
void Which(const fs::path& root)
{
    const Bytes any(std::begin(which_card), std::end(which_card)), known = MadeFor(any, 0xB486A8ED);
    const struct { const Bytes& card; const char* setting; bool super; const char* what; } want[] = {
        { any, "auto", false, "a TurboGrafx-16 for most cards" },
        { any, "supergrafx", true, "a SuperGrafx when the settings say so" },
        { known, "auto", true, "a SuperGrafx for a card made for it" },
        { known, "turbografx", false, "but not when the settings say no" },
    };
    int n = 0;
    for (const auto& w : want)
    {
        const std::string name = "Which" + std::to_string(n++);
        s_hub.game = root / name;
        s_hub.settings["pce.console"] = w.setting;
        Write(s_hub.game / "game" / kRetroGameFile, w.card);
        Session s;
        Check(s.Open(s_hub.game / "game"), "opens");
        s.Start();
        WaitPictures(3);
        s.Stop();
        const Bytes b = Read(s_hub.game / "saves" / (name + ".sav"));
        Check(b.size() == PCE_KEPT_SIZE && b[0x10] == (w.super ? 0x41 : 0x01), w.what);
    }
    s_hub.settings.clear();
}

// A program that waits for its picture chip for ever: the player is told, Reset and Stop work, and its save is on the disk
void Waits(const fs::path& root)
{
    s_hub.game = root / "Waits";
    const fs::path save = s_hub.game / "saves" / "Waits.sav";
    Write(s_hub.game / "game" / kRetroGameFile, Bytes(std::begin(stuck_card), std::end(stuck_card)));
    s_hub.log.clear();
    Session s;
    Check(s.Open(s_hub.game / "game"), "opens");
    s.Start();
    const auto told = [](int times) {
        for (int i = 0; i < 12000 && Said("stopped by itself") < times; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return Said("stopped by itself") >= times;
    };
    if (!told(1))
    {
        // (its thread would never come back, and neither would Stop)
        std::printf("FAILED: a picture that never ends\n");
        std::fflush(stdout);
        std::_Exit(1);
    }
    Check(WaitPictures(10) && Said("stopped by itself") == 1, "a program that waits for ever: said once, and the hub gets its pictures");
    s.family->reset(s.game);
    Check(told(2), "reset starts it again");
    s.Stop();
    Bytes b = Read(save);
    Check(b.size() == PCE_KEPT_SIZE && b[0x20] == 0x5A, "Stop comes back, and the save is there");
    fs::remove(save);
    Session now;   // stopped at once, most likely while it waits
    Check(now.Open(s_hub.game / "game"), "opens again");
    now.Start();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    now.Stop();
    b = Read(save);
    Check(b.empty() || (b.size() == PCE_KEPT_SIZE && b[0x20] == 0x5A), "stopped in the middle of it: the save is whole");
}

// What the hub's row says of files
void Row()
{
    const RomConsole& row = kLibraryConsole_pce.rom;
    std::string title = "x";
    const Bytes game = Game();
    Check(row.recognise(game.data(), game.size(), title) && title.empty(), "a card is recognised");
    Bytes header(512, 0);
    header.insert(header.end(), game.begin(), game.end());
    Check(row.recognise(header.data(), header.size(), title), "with a header too");
    const Bytes zeros(0x8000, 0), few(12, 1);
    Check(!row.recognise(zeros.data(), zeros.size(), title) && !row.recognise(few.data(), few.size(), title) && !row.recognise(nullptr, 0, title), "others aren't");
    Bytes disc(2352, 0);
    std::fill(disc.begin() + 1, disc.begin() + 11, (uint8_t)0xFF);
    Check(row.instead(disc.data(), disc.size()) && !row.instead(zeros.data(), zeros.size()), "a disc is told from it");
    Check(!std::strcmp(row.library, "recomparch_pce") && row.unfinished, "the library's name, and hidden until it is ready");
}

#ifndef _WIN32
// The disk is full: the system takes no more than 1 KB a file, so the new save (2 KB) is cut off, whatever the kit calls it while
// it is being written. The old save stays, and the player hears it.
void FullDisk(const fs::path& root)
{
    s_hub.game = root / "Full";
    const fs::path save = s_hub.game / "saves" / "Full.sav";
    Write(s_hub.game / "game" / kRetroGameFile, Game());
    Bytes old(PCE_KEPT_SIZE, 0x55);
    old[0x10] = 9;
    Write(save, old);
    signal(SIGXFSZ, SIG_IGN);   // (a write past the limit fails, as on a full disk, instead of ending the test)
    rlimit room{};
    getrlimit(RLIMIT_FSIZE, &room);
    const rlimit full{ 0x400, room.rlim_max };
    s_hub.log.clear();
    Session s;
    Check(s.Open(s_hub.game / "game"), "a game opens");
    Check(setrlimit(RLIMIT_FSIZE, &full) == 0, "the limit is set");
    s.Start();
    WaitPictures(45);
    const Bytes held = Read(save);
    Check(held == old, "a full disk: the old save stays whole");
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.log.find("the save couldn't be written to") != std::string::npos, "and that is said");
    }
    setrlimit(RLIMIT_FSIZE, &room); // room again
    s.Stop();
    const Bytes now = Read(save);
    Check(now.size() == old.size() && now[0x10] == 10 && now[0x7FF] == 0x55, "with room again it is written after all");
}

// Ended in the middle of it, again and again: there is always a whole save, never an older one than before
void Ended(const fs::path& root)
{
    s_hub.game = root / "Ended";
    const fs::path save = s_hub.game / "saves" / "Ended.sav";
    Write(s_hub.game / "game" / kRetroGameFile, BusyGame()); // (saves in every picture)
    Write(save, Bytes(PCE_KEPT_SIZE, 0));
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
        // Waits until this start has reached the save once, then ends it a different moment later each time: while playing, and
        // now and then in the middle of writing the next save
        bool ended_alone = false;
        for (int t = 0; t < 30000; t++)
        {
            const Bytes b = Read(save);
            if (b.size() == PCE_KEPT_SIZE && b[0x10] > last) break;
            if (waitpid(child, nullptr, WNOHANG) == child) { ended_alone = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        alone += ended_alone;
        std::this_thread::sleep_for(std::chrono::microseconds((i * 7919) % 120000));
        kill(child, SIGKILL);
        if (!ended_alone) waitpid(child, nullptr, 0);
        const Bytes b = Read(save);
        whole += b.size() == PCE_KEPT_SIZE && b[0x10] == b[0x14]; // (the program writes the second one last in each picture)
        forward += b.size() > 0x10 && b[0x10] >= last;
        last = b.size() > 0x10 ? b[0x10] : last;
    }
    Check(whole == kTimes && forward == kTimes, "ended while playing and saving: the save is always whole");
    Check(last == kTimes, "and every start reached it");
    Check(alone == 0, "no start ended by itself (it couldn't open the game)");
    std::printf("ended %d times, %d of its starts are in the save, %d ended by themselves\n", kTimes, last, alone);
}
#endif

// Stopped the way the hub does it, at 25 different moments: what the last picture left in the memory is in the file
void Stopped(const fs::path& root)
{
    s_hub.game = root / "Stopped";
    const fs::path save = s_hub.game / "saves" / "Stopped.sav";
    Write(s_hub.game / "game" / kRetroGameFile, BusyGame());
    int good = 0;
    constexpr int kTimes = 25;
    for (int i = 0; i < kTimes; i++)
    {
        Session s;
        if (!s.Open(s_hub.game / "game")) break;
        s.Start();
        WaitPictures(3);
        std::this_thread::sleep_for(std::chrono::microseconds((i * 7919) % 40000));
        s.Stop();
        const Bytes b = Read(save);
        good += b.size() == PCE_KEPT_SIZE && b[0x10] == i + 1;
    }
    Check(good == kTimes, "stopped at 25 moments: every start is in the save");
    size_t left = 0;
    for (const auto& e : fs::directory_iterator(save.parent_path())) left += e.path().filename() != save.filename();
    Check(left == 0, "and nothing half written beside it");
}

fs::path Folder(const char* what) // a new one for every run: two copies of this test may run at once
{
#ifdef _WIN32
    const int id = _getpid();
#else
    const int id = (int)getpid();
#endif
    const auto now = std::chrono::system_clock::now().time_since_epoch().count();
    for (int k = 0; k < 100; k++)
    {
        // (with letters no single Windows code page has, as in a player's name)
        const fs::path p = fs::temp_directory_path() / fs::path(u8"recomparch_pce_é_ñ_ポ_").concat(what + std::to_string(id) + "_" + std::to_string(now + k));
        std::error_code ec;
        if (fs::create_directory(p, ec)) return p;
    }
    std::printf("no folder of its own in %s\n", Utf8(fs::temp_directory_path()).c_str());
    std::exit(1);
}

int Play(int argc, char** argv)
{
    std::string file, library, pictures = "600";
    for (int i = 1; i + 1 < argc; i++)
    {
        const std::string a = argv[i];
        if (a == "--play") file = argv[++i];
        else if (a == "--library") library = argv[++i];
        else if (a == "--pictures") pictures = argv[++i];
    }
    Environment("RECOMP_RETRO_FAST", "1");
    Environment("RECOMP_RETRO_PICTURES", pictures.c_str());
    const fs::path root = Folder("play_");
    s_hub.game = root / "Play";
    Write(s_hub.game / "game" / kRetroGameFile, Read(file));
    Session s;
    const bool ok = s.Open(s_hub.game / "game", library);
    if (!ok) std::printf("not opened: %s\n", s.error);
    else
    {
        const auto t0 = std::chrono::steady_clock::now();
        s.family->start(s.game);
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const Bytes list = Read(s_hub.game / "missed_code.txt");
        std::printf("%llu pictures, sum %016llX, loud %llu, %.0f a second, %zu places missed\n%s", (unsigned long long)s_hub.pictures, (unsigned long long)s_hub.sum,
                    (unsigned long long)s_hub.loud, (double)s_hub.pictures / took, (size_t)std::count(list.begin(), list.end(), '\n'), s_hub.log.c_str());
    }
    std::error_code ec;
    fs::remove_all(root, ec);
    return !ok;
}
}   // namespace

int main(int argc, char** argv)
{
    if (argc > 1) return Play(argc, argv);
    const fs::path root = Folder("");
#ifndef _WIN32
    Ended(root); // (before there are threads: it forks)
    FullDisk(root);
#endif
    Row();
    Family(root);
    Stopped(root);
    Which(root);
    Waits(root);
    std::error_code ec;
    fs::remove_all(root, ec);
    Check(!fs::exists(root), "the test's folder is gone again");
    if (s_failed) std::printf("%d of %d checks FAILED\n", s_failed, s_checks);
    else std::printf("all %d TurboGrafx-16 family tests passed\n", s_checks);
    return s_failed != 0;
}
