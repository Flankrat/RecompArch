// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_sms_family_test: the libraries of the Master System, the Game Gear and the SG-1000 (recomparch_sms, _gg, _sg) as the hub
// drives them, with a made-up hub: opening a game file, with and without its compiled code, pictures and sound coming out, pads and
// settings going in, the cartridge's memory in the save file, pause and reset, the list of missed code, files that aren't games, a full
// disk, and a program that is stopped or ended at many different moments while it saves. The programs are ours (make_tests.py). What the
// kit does for every console (backups, saves that can't be read) is tested with the Game Boy's.
// Usage: recomparch_sms_family_test [--play <game.sms|.gg|.sg> [--library <file>] [--pictures N]]
//   --play: runs one game file as fast as it goes and prints check numbers of what came out
#include "family/family.h"
#include "platform/save_file.h"
#include "retro_mesen/sms_console.h"
#include "retro_mesen/sms_machine.h"
#include "sms_test_programs.inc"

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

const LibraryConsole* LibraryRow(size_t i)
{
    static const LibraryConsole* const rows[] = { &kLibraryConsole_sms, &kLibraryConsole_gg, &kLibraryConsole_sg, nullptr };
    return rows[i];
}

struct Hub
{
    std::mutex lock;
    fs::path game;
    std::map<std::string, std::string> settings;
    RaPad pad[2] = {};
    uint64_t pictures = 0, sound = 0, loud = 0, sum = 7;
    uint32_t rate = 0, w = 0, h = 0, sprites = 0;   // sprites: points of the last picture in their colour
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
    for (size_t i = 0; LibraryRow(i); i++)
        for (uint32_t k = 0; k < LibraryRow(i)->settingCount; k++)
            if (std::string(LibraryRow(i)->rom.family) + "." + LibraryRow(i)->settings[k].key == key) return LibraryRow(i)->settings[k].def;
    return nullptr;
}
int Present(const RaHost*, const RaFrame* f)
{
    std::lock_guard g(s_hub.lock);
    s_hub.pictures++;
    s_hub.w = f->width, s_hub.h = f->height, s_hub.aspect = f->aspect;
    s_hub.sprites = 0;
    for (uint32_t y = 0; y < f->height; y++)
    {
        const uint32_t* row = (const uint32_t*)((const char*)f->pixels + (size_t)y * f->pitch);
        Sum(row, f->width * 4u);
        s_hub.sprites += (uint32_t)std::count(row, row + f->width, 0xFF00ADFFu);
    }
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

// A console's family, out of its library: 0 the Master System's, 1 the Game Gear's, 2 the SG-1000's
const RaFamily* Family_Get(uint32_t abi, int console = 0)
{
    static const char* const files[] = { SMS_TEST_FAMILY, GG_TEST_FAMILY, SG_TEST_FAMILY };
#ifdef _WIN32
    const HMODULE lib = LoadLibraryA(files[console]);
    const auto get = lib ? (RaFamilyGetFn)(void*)GetProcAddress(lib, RA_FAMILY_GET_NAME) : nullptr;
#else
    void* const lib = dlopen(files[console], RTLD_NOW | RTLD_LOCAL);
    const auto get = lib ? (RaFamilyGetFn)dlsym(lib, RA_FAMILY_GET_NAME) : nullptr;
#endif
    if (!get)
    {
        std::printf("the console's library can't be loaded: %s\n", files[console]);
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
Bytes Game() { return Bytes(std::begin(show_file), std::end(show_file)); }
Bytes BusyGame() { return Bytes(std::begin(busy_file), std::end(busy_file)); }   // the same, but it writes into its save all the time
constexpr size_t kSave = 0x2000;

struct Session
{
    RaGame* game = nullptr;
    std::thread thread;
    char error[512] = {};
    int console = 0;
    const RaFamily* family = Family_Get(RA_FAMILY_ABI);

    explicit Session(int which = 0) : console(which), family(Family_Get(RA_FAMILY_ABI, which)) {}
    bool Open(const fs::path& install, const std::string& library = "")
    {
        const std::string dir = Utf8(install), file = Utf8(install / kRetroGameFile);
        RaGameInfo info{};
        info.struct_size = sizeof(info);
        info.game_id = "SMS00000000";
        info.console = LibraryRow((size_t)console)->rom.console;
        info.core = "core_sms";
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
    Check(f->setting_count == RA_SMS_SETTING_COUNT && !std::strcmp(f->id, kLibraryConsole_sms.rom.family), "the row in the hub and the library agree");

    Session s;
    Check(s.Open(install), "opens a game file");
    s.Start();
    Check(WaitPictures(60), "pictures come");
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.w == 256 && s_hub.h == 192 && s_hub.rate == SMS_SOUND_RATE, "the picture's size, and the sound's rate");
        Check(s_hub.aspect > 1.52f && s_hub.aspect < 1.53f, "a television's shape");
        Check(s_hub.sprites == 8 * 64, "eight sprites in a line");
        Check(s_hub.sound > 80000 && s_hub.loud > 40000, "sound comes with them");
        s_hub.pad[0].connected = s_hub.pad[1].connected = 1;
        s_hub.pad[0].buttons = 0x2000 | 0x0010 | 0x0008; // B, Start, right
        s_hub.pad[1].buttons = 0x1000 | 0x0004 | 0x0008; // A, left and right at once
        s_hub.pad[1].ly = 30000;
        s_hub.settings["sms.sprites"] = "1";
    }
    f->apply_settings(s.game);
    WaitPictures(45);
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.sprites == 12 * 64, "all twelve, while playing");
    }
    Bytes kept = Read(save);
    Check(kept.size() == kSave && kept[0] == 1, "the cartridge's memory is written once it is quiet: the first start");
    Check(kept.size() > 2 && kept[1] == (0xFF & ~(SMS_2 | SMS_RIGHT) & ~0x40) && kept[2] == (0xFF & ~0x04), "both pads reach the game, never left with right");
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
    Check(kept.size() == kSave && kept[0] == 2, "reset starts the program again and keeps the memory");
    Check(Share("compiled") == 0 && Share("rom") > 90 && Share("all") > 99.9 && Share("all") < 100.1, "the shares of compiled and interpreted code");
    const Bytes list = Read(s_hub.game / "missed_code.txt");
    Check(std::string(list.begin(), list.end()).find("sms rom 2010 1\n") != std::string::npos, "code that wasn't compiled is noted");

    // the same with its compiled code
    Session again;
    s_hub.log.clear();
    Check(again.Open(install, SMS_TEST_GAME), "opens again");
    again.Start();
    WaitPictures(30);
    again.Stop();
    Check(Read(save).size() == kSave && Read(save)[0] == 3, "the save is loaded");
    Check(Share("compiled") > 94, "compiled code runs");
    Check(s_hub.log.find("interpreted: ") == std::string::npos, "without a word about interpreting");
    s_hub.log.clear();
    s_hub.settings["sms.compiled"] = "0";
    Session off;
    Check(off.Open(install, SMS_TEST_GAME), "with the compiled code switched off");
    off.Start();
    WaitPictures(5);
    off.Stop();
    Check(Share("compiled") == 0 && s_hub.log.find("its settings ask for") != std::string::npos, "it is interpreted, and says so");
    s_hub.settings.clear();
    Write(root / "Other" / kRetroGameFile, BusyGame());
    s_hub.log.clear();
    Session other;
    Check(other.Open(root / "Other", SMS_TEST_GAME) && s_hub.log.find("made from another file") != std::string::npos, "another game's code isn't used");
    other.Start(), other.Stop();

    // files that aren't games
    Session bad;
    Write(root / "Bad" / kRetroGameFile, Bytes(20480, 7));
    Check(!bad.Open(root / "Bad") && std::strstr(bad.error, "isn't a Master System"), "a file that isn't one");
    Check(!bad.Open(root / "None") && std::strstr(bad.error, "can't be read"), "no file at all");
}

int Said(const char* what)
{
    std::lock_guard g(s_hub.lock);
    int n = 0;
    for (size_t at = 0; (at = s_hub.log.find(what, at)) != std::string::npos; at++) n++;
    return n;
}

// A new game saves and deletes its save again: the file follows, and is still empty at the next start
void Deleted(const fs::path& root)
{
    s_hub.settings.clear();
    s_hub.game = root / "Deleted";
    const fs::path save = s_hub.game / "saves" / "Deleted.sav";
    Write(s_hub.game / "game" / kRetroGameFile, Bytes(std::begin(keeps8_file), std::end(keeps8_file)));
    for (int start = 0; start < 2; start++)
    {
        Session s;
        Check(s.Open(s_hub.game / "game"), "opens");
        s.Start();
        WaitPictures(50);   // (written once it is quiet for half a second; taken back after a second)
        Bytes b = Read(save);
        Check(b.size() == kSave && b[0x10] == 0x77, "a new save is written");
        WaitPictures(60);
        b = Read(save);
        Check(b == Bytes(kSave, 0), "deleted in the game: deleted in the file too");
        s.Stop();
        Check(Read(save) == Bytes(kSave, 0), "also after Stop");
    }
}

// The two others: each library is its own console
void Others(const fs::path& root)
{
    s_hub.settings.clear();
    for (const int console : { 1, 2 })
    {
        const LibraryConsole& row = *LibraryRow((size_t)console);
        s_hub.game = root / row.rom.family;
        Write(s_hub.game / "game" / kRetroGameFile, console == 1 ? Bytes(std::begin(gear_file), std::end(gear_file)) : Bytes(std::begin(sg_file), std::end(sg_file)));
        s_hub.pictures = s_hub.sound = s_hub.loud = 0;
        Session s(console), wrong;
        Check(!std::strcmp(s.family->id, row.rom.family) && s.family->setting_count == row.settingCount && !std::strcmp(s.family->name, row.rom.name), "the row and the library agree");
        wrong.console = console;
        Check(!wrong.Open(s_hub.game / "game"), "the Master System's library doesn't take another console's games");
        Check(s.Open(s_hub.game / "game"), "opens");
        s.Start();
        Check(WaitPictures(30), "pictures come");
        s.Stop();
        Check(s_hub.w == (console == 1 ? 160u : 256u) && s_hub.h == (console == 1 ? 144u : 192u), "in the console's size");
        Check(console == 2 || s_hub.loud > 10000, "and sound");
        Check(!fs::exists(s_hub.game / "saves" / (std::string(row.rom.family) + ".sav")), "a game that keeps nothing gets no save file");
    }
}

// What the hub's rows say of files
void Row()
{
    const RomConsole &row = kLibraryConsole_sms.rom, &sg = kLibraryConsole_sg.rom;
    std::string title = "x";
    const Bytes game = Game(), gear(std::begin(gear_file), std::end(gear_file));
    Check(row.recognise(game.data(), game.size(), title) && title == "Own Show", "a game is recognised, homebrew by its name too");
    Check(kLibraryConsole_gg.rom.recognise(gear.data(), gear.size(), title) && title.empty(), "one without a name");
    Bytes header(512, 0);
    header.insert(header.end(), game.begin(), game.end());
    Check(row.recognise(header.data(), header.size(), title) && title == "Own Show", "with 512 bytes in front too");
    const Bytes zeros(0x8000, 0), few(12, 1);
    Check(!row.recognise(zeros.data(), zeros.size(), title) && !row.recognise(few.data(), few.size(), title) && !row.recognise(nullptr, 0, title), "others aren't");
    Check(!sg.recognise(game.data(), game.size(), title), "too large for an SG-1000");
    for (size_t i = 0; LibraryRow(i); i++) Check(!LibraryRow(i)->rom.unfinished && *LibraryRow(i)->rom.buttons, "shown to players, with its buttons");
}

// The disk is full: the old save stays, and the player hears it. The writing of saves (platform/save_file.h) is told to fail where a
// full disk shows. That reaches only the family inside this program (cmake/sms.cmake), not the one in the library.
void FullDisk(const fs::path& root)
{
    for (const bool compiled : { false, true })
    {
        s_hub.game = root / "Full";
        fs::remove_all(s_hub.game);
        const fs::path save = s_hub.game / "saves" / "Full.sav";
        Write(s_hub.game / "game" / kRetroGameFile, Game());
        Bytes old(kSave, 0x55);
        old[0] = 9;
        Write(save, old);
        s_hub.log.clear();
        Session s;
        s.family = ra_family_get(RA_FAMILY_ABI);
        Check(s.Open(s_hub.game / "game", compiled ? SMS_TEST_GAME : ""), "a game opens");
        g_saveFileFailClose = +[](const fs::path&) { return true; };
        s.Start();
        WaitPictures(60);
        Check(Read(save) == old, "a full disk: the old save stays whole");
        Check(Said("The game's save couldn't be written.") == 1, "and that is said");
        // room again
        g_saveFileFailClose = nullptr;
        s.Stop();
        const Bytes now = Read(save);
        Check(now.size() == old.size() && now[0] == 10 && now[0x7FF] == 0x55, "with room again it is written after all");
    }
}

// Stopped or ended in the middle of it, again and again. Each time is a process of its own (EndedChild) that ends the way
// runtime/main.cpp does: as soon as start() is back. The program fills its memory with one number after the other and
// then rests, as real games do: a save of two halves would show two numbers.
unsigned Starts(const Bytes& save) { return save.empty() ? 0 : save[0]; }   // (each start counts itself there)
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
    if (!s.Open(s_hub.game / "game", compiled ? SMS_TEST_GAME : "")) EndNow(3);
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
        Write(save, Bytes(kSave, 0));
        unsigned last = 0;
        for (const char* how : { "kill", "stop", "reset" })
        {
            const int times = how[0] == 'k' ? 24 : 12;   // (24 stops in all, half of them straight after a reset)
            int whole = 0, right = 0, ends = 0;
            for (int i = 0; i < times; i++)
            {
                Bytes start = Read(save);
                start.resize(kSave);
                std::fill(start.begin() + 0x100, start.end(), (uint8_t)0);
                start[0x18] = 2;   // (make_tests.py: save, then rest)
                Write(save, start);
                const int code = RunEnded(how, (int)(random() % 60000) * 2 + i % 2, compiled);
                ends += code == (how[0] == 'k' ? 9 : 0);
                const Bytes b = Read(save);
                whole += b.size() == kSave && std::count(b.begin() + 0x100, b.end(), b[0x100]) == kSave - 0x100;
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
        good += b.size() == kSave && b[0] == i + 1;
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
        const fs::path p = fs::temp_directory_path() / fs::path(u8"recomparch_sms_é_ñ_ポ_").concat(what + std::to_string(id) + "_" + std::to_string(now + k));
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
    Session s(file.ends_with(".gg") ? 1 : file.ends_with(".sg") ? 2 : 0);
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
    Deleted(root);
    Others(root);
    std::error_code ec;
    fs::remove_all(root, ec);
    Check(!fs::exists(root), "the test's folder is gone again");
    if (s_failed) std::printf("%d of %d checks FAILED\n", s_failed, s_checks);
    else std::printf("all %d Master System, Game Gear and SG-1000 family tests passed\n", s_checks);
    return s_failed != 0;
}
