// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_nes_family_test: the NES family as the hub drives it, with a made-up hub: opening a game file, pictures and
// sound coming out, both pads and settings going in, the battery's memory in the save file, reset, the list of missed code,
// files that aren't games; on Linux also a full disk and a program that is ended while it saves. The program is ours
// (make_machine.py). What the kit does for every console (backups, pause, saves that can't be read) is tested with the Game Boy's.
// Usage: recomparch_nes_family_test [--play <game.nes> [--library <file>] [--pictures N]]
//   --play: runs one game file as fast as it goes and prints check numbers of what came out
#include "nes_family_game.inc"
#include "retro/retro_family.h"
#include "retro_mesen/nes_family.h"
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
    return it == s_hub.settings.end() ? nullptr : it->second.c_str();
}
int Present(const RaHost*, const RaFrame* f)
{
    std::lock_guard g(s_hub.lock);
    s_hub.pictures++;
    s_hub.w = f->width, s_hub.h = f->height, s_hub.aspect = f->aspect;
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
Bytes Game() { return Bytes(family_game, family_game + sizeof family_game); }

struct Session
{
    RaGame* game = nullptr;
    std::thread thread;
    char error[512] = {};
    const RaFamily* family = Nes_Family(RA_FAMILY_ABI);

    bool Open(const fs::path& install, const std::string& library = "")
    {
        const std::string dir = Utf8(install);
        RaGameInfo info{};
        info.struct_size = sizeof(info);
        info.game_id = "NES00000000";
        info.console = "nes";
        info.core = "core_nes";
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
    for (int i = 0; i < 4000 && Pictures() < want; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return Pictures() >= want;
}

void Family(const fs::path& root)
{
    s_hub.game = root / "Counter";
    const fs::path install = s_hub.game / "game", save = s_hub.game / "saves" / "Counter.sav";
    Write(install / kRetroGameFile, Game());
    const RaFamily* f = Nes_Family(RA_FAMILY_ABI);
    Check(f && !Nes_Family(RA_FAMILY_ABI + 1), "only this program's interface version");

    Session s;
    Check(s.Open(install), "opens a game file");
    s.Start();
    Check(WaitPictures(60), "pictures come");
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.w == 256 && s_hub.h == 224 && s_hub.rate == 48000, "the picture's size, its edges hidden, and the sound's rate");
        Check(s_hub.aspect > 1.30f && s_hub.aspect < 1.31f, "a television's shape");
        Check(s_hub.sound > 40000 && s_hub.loud > 10000, "sound comes with them");
        s_hub.pad[0].connected = s_hub.pad[1].connected = 1;
        s_hub.pad[0].buttons = 0x1000 | 0x0010 | 0x0008; // A, Start, right
        s_hub.pad[1].buttons = 0x4000 | 0x0004 | 0x0008; // X, left and right at once
        s_hub.pad[1].ly = 30000;
        s_hub.settings["nes.edges"] = "1";
    }
    f->apply_settings(s.game);
    WaitPictures(45);
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.h == 240 && s_hub.aspect > 1.21f && s_hub.aspect < 1.22f, "the edges shown, while playing");
        Check(s_hub.point >> 24 == 0xFF && (s_hub.point & 0xFFFFFF) != 0, "the picture shows the held buttons as its colour");
    }
    Bytes kept = Read(save);
    Check(kept.size() == 0x2000 && kept[0] == 1, "the battery's memory is written once it is quiet: the first start");
    Check(kept.size() > 2 && kept[1] == 0x89 && kept[2] == 0x12, "both pads reach the game: A Start right; B up, and never left with right");
    f->reset(s.game);
    WaitPictures(5);
    s.Stop();
    kept = Read(save);
    Check(kept.size() == 0x2000 && kept[0] == 2, "reset starts the program again and keeps the cartridge's memory");
    {
        // who ran the code, as the log says it at the end: nothing compiled here, and the shares make a whole
        std::lock_guard g(s_hub.lock);
        const size_t at = s_hub.log.rfind("instructions: ");
        double compiled = -1, rom = -1, ram = -1, events = -1;
        if (at != std::string::npos)
            std::sscanf(s_hub.log.c_str() + at, "instructions: %lf %% compiled, %lf %% interpreted from the cartridge, %lf %% from RAM, %lf %% at events", &compiled,
                        &rom, &ram, &events);
        Check(compiled == 0 && rom > 50 && ram >= 0 && events == 0 && compiled + rom + ram > 99.9 && compiled + rom + ram < 100.1, "the shares of compiled and interpreted code");
    }
    const Bytes list = Read(s_hub.game / kRetroMissedFile);
    Check(std::string(list.begin(), list.end()).find("nes rom 6000 38\n") != std::string::npos, "code that wasn't compiled is noted");
    Session again;
    Check(again.Open(install), "opens again");
    again.Start();
    WaitPictures(3);
    again.Stop();
    Check(Read(save)[0] == 3, "the save is loaded");

    // files that aren't games
    Session bad;
    Write(root / "Bad" / kRetroGameFile, Bytes(20, 7));
    Check(!bad.Open(root / "Bad") && std::strstr(bad.error, ".nes file"), "a file that isn't one");
    Bytes board = Game();
    board[6] = 0x52, board[7] = 0x50;
    Write(root / "Board" / kRetroGameFile, board);
    Check(!bad.Open(root / "Board") && std::strstr(bad.error, "board"), "a board nobody knows");
    Check(!bad.Open(root / "None") && std::strstr(bad.error, "can't be read"), "no file at all");
}

// Saves in the cartridge's own program chip (make_machine.py flash_game): the file lists what differs from the game file. A new cartridge
// has nothing to list, and the save has to be loaded all the same.
void Flash(const fs::path& root)
{
    static const char* const names[2] = { "Flash111", "Flash30" };
    for (int which = 0; which < 2; which++)
    {
        s_hub.game = root / names[which];
        const fs::path install = s_hub.game / "game", save = s_hub.game / "saves" / (std::string(names[which]) + ".sav");
        const uint8_t at = which ? 0x40 : 0x80;
        Write(install / kRetroGameFile, Bytes(flash_games[which], flash_games[which] + sizeof flash_games[which]));
        const auto start = [&](uint16_t buttons = 0) {   // plays a moment; the number of starts in the file afterwards, 0: none, -1: another kind of file
            {
                std::lock_guard g(s_hub.lock);
                s_hub.pad[0] = {}, s_hub.pad[1] = {};
                s_hub.pad[0].connected = 1, s_hub.pad[0].buttons = buttons;
                s_hub.log.clear();
            }
            Session s;
            if (!s.Open(install)) return -2;
            s.Start();
            WaitPictures(10);
            s.Stop();
            const Bytes b = Read(save);
            if (b.empty() || std::string(b.begin(), b.end()) == "PATCHEOF") return 0;
            const Bytes head = { 'P', 'A', 'T', 'C', 'H', 0, at, 0, 0, 1 };
            return b.size() > 14 && std::equal(head.begin(), head.end(), b.begin()) ? (int)b[10] : -1;
        };
        Check(start() == 1, "a save in the program's chip is written");
        Check(start() == 2 && start() == 3, "and loaded at the next start, not begun anew");
        Check(s_hub.log.find("save loaded") != std::string::npos && s_hub.log.find("isn't this game's") == std::string::npos, "the log says so");
        // a file as RecompArch wrote it before it could load them
        Write(save, Bytes{ 'P', 'A', 'T', 'C', 'H', 0, at, 0, 0, 1, 7, 'E', 'O', 'F' });
        Check(start() == 8, "a file from before that is loaded too");
        Check(start(0x1000) == 0 && start() == 1, "a save that the game deleted stays deleted");
        const Bytes strange(100, 0x33);
        Write(save, strange);
        Check(start() == 1 && s_hub.log.find("isn't this game's") != std::string::npos, "a file of another kind isn't used, and the player hears it");
        bool kept = false;
        for (const auto& e : fs::recursive_directory_iterator(s_hub.game)) kept = kept || (e.is_regular_file() && Read(e.path()) == strange);
        Check(kept, "a copy of it is kept");
    }
    std::lock_guard g(s_hub.lock);
    s_hub.pad[0] = {};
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
    s_hub.log.clear();
    Session s;
    Check(s.Open(s_hub.game / "game"), "a game opens");
    s.Start();
    WaitPictures(40);
    const Bytes held = Read(save);
    Check(held == old, "a full disk: the old save stays whole");
    Check(s_hub.log.find("the save couldn't be written to") != std::string::npos, "and that is said");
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
    busy[16 + 0x6000 + family_game_busy] = 0xEE; // INC 6003 at every turn, instead of a BIT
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
        // This game changes its save in every picture, so the family writes it only every kSaveBusyPictures (300) pictures:
        // a fixed 150 to 340 ms saw 0 of 25 starts in the save, most likely because not even the first write came. So wait
        // until this start has reached the save once (at most 2 s, or until the child ends by itself), then end it a
        // different moment later each time: while playing, and now and then in the middle of writing the next save.
        bool ended_alone = false;
        for (int t = 0; t < 2000; t++)
        {
            const Bytes b = Read(save);
            if (b.size() == 0x2000 && b[0] > last) break;
            if (waitpid(child, nullptr, WNOHANG) == child) { ended_alone = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        alone += ended_alone;
        std::this_thread::sleep_for(std::chrono::microseconds((i * 7919) % 120000));
        kill(child, SIGKILL);
        if (!ended_alone) waitpid(child, nullptr, 0);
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
    for (int i = 1; i + 1 < argc; i++)
    {
        const std::string a = argv[i];
        if (a == "--play") file = argv[++i];
        else if (a == "--library") library = argv[++i];
        else if (a == "--pictures") pictures = argv[++i];
    }
    const fs::path root = NewRunFolder("recomparch_nes_play");
    s_hub.game = root / "Play";
    Write(s_hub.game / "game" / kRetroGameFile, Read(file));
    Environment("RECOMP_RETRO_FAST", "1");
    Environment("RECOMP_RETRO_PICTURES", pictures.c_str());
    Session s;
    const bool ok = s.Open(s_hub.game / "game", library);
    if (!ok) std::printf("not opened: %s\n", s.error);
    else
    {
        const auto t0 = std::chrono::steady_clock::now();
        s.family->start(s.game);
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const Bytes list = Read(s_hub.game / kRetroMissedFile);
        std::printf("%llu pictures, sum %016llX, %.0f a second, %zu places missed\n%s", (unsigned long long)s_hub.pictures, (unsigned long long)s_hub.sum,
                    (double)s_hub.pictures / took, (size_t)std::count(list.begin(), list.end(), '\n'), s_hub.log.c_str());
    }
    fs::remove_all(root);
    return !ok;
}
}   // namespace

int main(int argc, char** argv)
{
    if (argc > 1) return Play(argc, argv);
    // (a folder with letters no single Windows code page has, as in a player's name)
    const fs::path root = NewRunFolder(u8"recomparch_nes_family_test_é_ñ_ポ");
#ifdef __linux__
    Ended(root); // (before there are threads: it forks)
    Family(root);
    Flash(root);
    FullDisk(root);
#else
    Family(root);
    Flash(root);
#endif
    fs::remove_all(root);
    std::printf(s_failed ? "%d of %d checks FAILED\n" : "all NES family tests passed\n", s_failed, s_checks);
    return s_failed != 0;
}
