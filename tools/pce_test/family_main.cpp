// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_pce_family_test: the TurboGrafx-16's library (recomparch_pce) as the hub drives it, with a made-up hub: opening a game
// file, with and without its compiled code, pictures and sound coming out, pads and settings going in, the backup memory in the save
// file, pause and reset, the list of missed code, files that aren't cards, a full disk, a program that is stopped or ended at
// many different moments while it saves; which console a card gets, and a program that waits for its
// picture chip for ever. The programs are ours (make_tests.py). What the kit does for every
// console (backups, saves that can't be read) is tested with the Game Boy's.
// Usage: recomparch_pce_family_test [--play <game.pce> [--library <file>] [--pictures N]]
//   --play: runs one game file as fast as it goes and prints check numbers of what came out
#include "family/family.h"
#include "made_for.h"
#include "platform/save_file.h"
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
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <csignal>
#include <dlfcn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

extern "C" const RaFamily* ra_family_get(uint32_t abi);   // the family inside this program (FullDisk)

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
    fs::path systemCard;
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
    if (kind == RA_PATH_SYSTEM_CARD)
    {
        std::snprintf(out, n, "%s", Utf8(s_hub.systemCard).c_str());
        return s_hub.systemCard.empty() ? RA_ERR_FAILED : RA_OK;
    }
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

    bool Open(const fs::path& install, const std::string& library = "", const fs::path& image = {})
    {
        const std::string dir = Utf8(install), file = Utf8(image.empty() ? install / kRetroGameFile : image);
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

// A CD game: a disc made here, and a program of ours in the System Card's place (make_tests.py drive()), which reads it and plays
// its music. Without a System Card file it says so
void Disc(const fs::path& root)
{
    s_hub.game = root / "Disc";
    s_hub.settings.clear();
    const fs::path install = s_hub.game / "game", cue = install / "image" / "Own Disc.cue";
    fs::create_directories(cue.parent_path());
    Bytes data(16 * 2048), music(750 * 2352);
    for (size_t i = 0; i < data.size(); i++) data[i] = (uint8_t)(i / 2048 + i);
    std::memcpy(&data[2048 + 0x20], "PC Engine CD-ROM SYSTEM", 23);
    for (size_t i = 0; i < music.size(); i += 2) music[i + 1] = i / 200 % 2 ? 0x20 : 0xE0;   // (a loud square)
    const auto put = [](const fs::path& p, const void* d, size_t n) { std::ofstream(p, std::ios::binary).write((const char*)d, (std::streamsize)n); };
    put(cue.parent_path() / "1.iso", data.data(), data.size()), put(cue.parent_path() / "2.bin", music.data(), music.size());
    const std::string sheet = "FILE \"1.iso\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\nFILE \"2.bin\" BINARY\n  TRACK 02 AUDIO\n    PREGAP 00:02:00\n    INDEX 01 00:00:00\n";
    put(cue, sheet.data(), sheet.size());
    Session none;
    Check(!none.Open(install, "", cue) && std::strstr(none.error, "System Card"), "a CD game without a System Card says what it needs");
    s_hub.systemCard = root / "card.pce";
    put(s_hub.systemCard, drive_card, sizeof drive_card);
    const int before = Said("interpreted");
    Session s;
    Check(s.Open(install, PCE_TEST_GAME, cue) && Said("interpreted") == before, "with one it opens, and nobody is told to build it");
    s_hub.pictures = s_hub.sound = s_hub.loud = 0;
    s.Start();
    std::this_thread::sleep_for(std::chrono::seconds(3));
    s.Stop();
    Check(s_hub.pictures > 100 && s_hub.loud > 48000, "it plays, and the disc's music is heard");
    std::ofstream(s_hub.systemCard, std::ios::binary | std::ios::trunc) << "no card";
    Session bad;
    Check(!bad.Open(install, "", cue) && std::strstr(bad.error, "Add it again"), "a damaged System Card says so");
    s_hub.systemCard.clear();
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
    Check(!std::strcmp(row.library, "recomparch_pce") && !row.unfinished, "the library's name, and shown to players");
}

// The disk is full: the old save stays, and the player hears it. The writing of saves (platform/save_file.h) is told to fail where a
// full disk shows. That reaches only the family inside this program (cmake/pce.cmake), not the one in the library.
void FullDisk(const fs::path& root)
{
    for (const bool compiled : { false, true })
    {
        s_hub.game = root / "Full";
        fs::remove_all(s_hub.game);
        const fs::path save = s_hub.game / "saves" / "Full.sav";
        Write(s_hub.game / "game" / kRetroGameFile, Game());
        Bytes old(PCE_KEPT_SIZE, 0x55);
        old[0x10] = 9;
        Write(save, old);
        s_hub.log.clear();
        Session s;
        s.family = ra_family_get(RA_FAMILY_ABI);
        Check(s.Open(s_hub.game / "game", compiled ? PCE_TEST_GAME : ""), "a game opens");
        g_saveFileFailClose = +[](const fs::path&) { return true; };
        s.Start();
        WaitPictures(60);
        Check(Read(save) == old, "a full disk: the old save stays whole");
        Check(Said("The game's save couldn't be written.") == 1, "and that is said");
        // room again
        g_saveFileFailClose = nullptr;
        s.Stop();
        const Bytes now = Read(save);
        Check(now.size() == old.size() && now[0x10] == 10 && now[0x7FF] == 0x55, "with room again it is written after all");
    }
}

// Stopped or ended in the middle of it, again and again. Each time is a process of its own (EndedChild) that ends the way
// runtime/main.cpp does: as soon as start() is back. The program fills its memory with one number after the other and
// then rests, as real games do: a save of two halves would show two numbers.
unsigned Starts(const Bytes& save) { return save.size() > 0x10 ? save[0x10] : 0; }   // (each start counts itself there)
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
    const unsigned before = Starts(Read(save));
    Environment("RECOMP_RETRO_FAST", "1");
    Session s;
    if (!s.Open(s_hub.game / "game", compiled ? PCE_TEST_GAME : "")) EndNow(3);
    if (compiled && Said("interpreted: ")) EndNow(6);   // (the library isn't used)
    std::thread([&] {
        if (!WaitPictures(1)) EndNow(4);
        // (ended: not before this start is in the save, or a slow PC would never get further)
        for (int i = 0; how == "kill" && Starts(Read(save)) == before; i++)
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
        Write(save, Bytes(PCE_KEPT_SIZE, 0));
        unsigned last = 0;
        for (const char* how : { "kill", "stop", "reset" })
        {
            const int times = how[0] == 'k' ? 24 : 12;   // (24 stops in all, half of them straight after a reset)
            int whole = 0, right = 0, ends = 0;
            for (int i = 0; i < times; i++)
            {
                Bytes start = Read(save);
                start.resize(PCE_KEPT_SIZE);
                std::fill(start.begin() + 0x100, start.end(), (uint8_t)0);
                start[0x18] = 2;   // (make_tests.py: save, then rest)
                Write(save, start);
                const int code = RunEnded(how, (int)(random() % 60000) * 2 + i % 2, compiled);
                ends += code == (how[0] == 'k' ? 9 : 0);
                const Bytes b = Read(save);
                whole += b.size() == PCE_KEPT_SIZE && std::count(b.begin() + 0x100, b.end(), b[0x100]) == PCE_KEPT_SIZE - 0x100;
                // every start counts itself in the save, a reset once more if the program still got to run after it
                const unsigned now = Starts(b);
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
    if (argc == 5 && !std::strcmp(argv[1], "--ended")) return EndedChild(argv[2], std::atoi(argv[3]), argv[4][0] == '1');
    if (argc > 1) return Play(argc, argv);
    const fs::path root = Folder("");
    Ended(root);   // (before there are threads: it forks)
    FullDisk(root);
    Row();
    Family(root);
    Stopped(root);
    Which(root);
    Disc(root);
    Waits(root);
    std::error_code ec;
    fs::remove_all(root, ec);
    Check(!fs::exists(root), "the test's folder is gone again");
    if (s_failed) std::printf("%d of %d checks FAILED\n", s_failed, s_checks);
    else std::printf("all %d TurboGrafx-16 family tests passed\n", s_checks);
    return s_failed != 0;
}
