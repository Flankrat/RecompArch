// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_vb_family_test: the Virtual Boy family as the hub drives it, with a made-up hub: opening a game file, pictures and
// sound coming out at the console's rate, both crosses and the settings going in, the cartridge's memory in the save file, pause,
// reset, the list of missed code, a library of compiled code against the interpreter, libraries that don't fit, files that aren't
// games; on Linux also a full disk and a program that is ended while it saves. The program is ours (make_family.py). What the kit
// does for every console (backups, saves that can't be read) is tested with the Game Boy's.
// Usage: recomparch_vb_family_test [--play <game.vb> [--library <file>] [--pictures N] [--mash] [--missed <file>] [--shot <file.ppm>]]
//   --play: runs one game file as fast as it goes and prints check numbers of what came out. --mash: buttons held in turn.
//   --missed: the list of code that wasn't compiled, for the next build. --shot: the last picture
#include "platform/save_file.h"
#include "vb_family_game.inc"
#include "retro/retro_family.h"
#include "retro_vb/vb_cartridge.h"
#include "retro_vb/vb_family.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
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
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
typedef std::vector<uint8_t> Bytes;

namespace
{
constexpr size_t kSave = 0x10000;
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
    uint64_t pictures = 0, sound = 0, loud = 0, side[2] = {}, sum = 7, seen = 7, heard = 7;
    uint32_t rate = 0, w = 0, h = 0, left = 0, right = 0; // left, right: a dot in the left and in the right quarter
    float aspect = 0;
    std::vector<uint32_t> last;
    std::string log, notices;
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
    s_hub.w = f->width, s_hub.h = f->height, s_hub.aspect = f->aspect;
    const uint32_t* line = (const uint32_t*)((const char*)f->pixels + (size_t)100 * f->pitch);
    s_hub.left = line[f->width / 4], s_hub.right = line[f->width * 3 / 4 + 40];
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
    for (uint32_t i = 0; i < b->frames * b->channels; i++) s_hub.loud += std::abs(((const int16_t*)b->samples)[i]) > 200;
    for (uint32_t i = 0; i < b->frames * 2; i++) s_hub.side[i & 1] += std::abs(((const int16_t*)b->samples)[i]);
    Sum(s_hub.heard, b->samples, b->frames * b->channels * 2u);
    return RA_OK;
}
int Pad(const RaHost*, uint32_t port, RaPad* out)
{
    std::lock_guard g(s_hub.lock);
    if (port) return RA_ERR_ARGS;
    *out = s_hub.pad;
    if (s_hub.mash)   // each button for 8 pictures, then 8 without; Start in between; the right stick too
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
Bytes Game() { return Bytes(family_game, family_game + sizeof family_game); }

struct Session
{
    ~Session()
    {
        if (thread.joinable()) Stop();
        RetroFamily_Close(game);
    }
    const RaFamily* family = Vb_Family(RA_FAMILY_ABI);
    RaGame* game = nullptr;
    std::thread thread;
    char error[512] = {};

    bool Open(const fs::path& install, const std::string& library = "")
    {
        const std::string dir = Utf8(install);
        RaGameInfo info{};
        info.struct_size = sizeof(info);
        info.game_id = "VB00000000";
        info.console = "vb";
        info.core = "core_vb";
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

void Family(const fs::path& root)
{
    s_hub.game = root / "Counter";
    const fs::path install = s_hub.game / "game", save = s_hub.game / "saves" / "Counter.sav";
    Write(install / kRetroGameFile, Game());
    const RaFamily* f = Vb_Family(RA_FAMILY_ABI);
    Check(f && !Vb_Family(RA_FAMILY_ABI + 1), "only this program's interface version");
    Check(f && !std::strcmp(f->id, "vb") && !std::strcmp(f->name, "Virtual Boy") && f->setting_count == 3, "its name and its settings");

    Session s;
    Check(s.Open(install), "opens a game file");
    s.Start();
    Check(WaitPictures(60), "pictures come");
    uint32_t dim = 0;
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.w == 384 && s_hub.h == 224 && s_hub.aspect == 0 && s_hub.rate == 48000, "one eye's picture, square dots, and the sound's rate");
        dim = s_hub.left;
        Check(dim > 0xFF000000u && !(dim & 0xFFFF) && s_hub.right == dim, "the left eye's picture, all of it lit, in red");
        Check(s_hub.sound > 50000 && s_hub.loud > 20000, "sound comes with them");
        Check(s_hub.side[0] > s_hub.side[1] * 3 / 2 && s_hub.side[1] > 0, "the game's tone is louder on the left, and it is here");
        s_hub.pad.connected = 1;
        s_hub.pad.buttons = 0x1000 | 0x0010 | 0x0008; // A, Start, right
        s_hub.pad.lx = s_hub.pad.ry = 8000, s_hub.pad.ly = s_hub.pad.rx = -8000, s_hub.pad.lt = s_hub.pad.rt = 60; // nothing: sticks and triggers barely moved
        s_hub.settings["vb.view"] = "right";
    }
    f->apply_settings(s.game);
    WaitPictures(45);
    {
        std::lock_guard g(s_hub.lock);
        Check(s_hub.left > dim && s_hub.right == 0xFF000000u, "the right eye's picture, half of it lit, and brighter while A is held");
        s_hub.settings["vb.view"] = "side";
        s_hub.settings["vb.colour"] = "grey";
    }
    const Bytes kept = Read(save);
    Check(kept.size() == kSave && kept[0] == 1 && !kept[1], "the cartridge's memory is written once it is quiet: the first start");
    Check(kept.size() == kSave && kept[4] == 0x06 && kept[5] == 0x11, "the buttons reach the game: A, Start and the left cross to the right");
    f->apply_settings(s.game);
    WaitPictures(5);
    {
        std::lock_guard g(s_hub.lock);
        const uint32_t v = s_hub.left & 0xFF;
        Check(s_hub.w == 768 && s_hub.h == 224 && v && s_hub.left == (0xFF000000u | v * 0x010101u) && s_hub.right == 0xFF000000u,
              "side by side in grey: the left eye on the left");
        s_hub.settings["vb.view"] = "glasses";
        s_hub.pad.buttons = 0x4000 | 0x0100 | 0x0020 | 0x0004 | 0x0008 | 0x0001; // X, left shoulder, Back, left and right at once, up
        s_hub.pad.rt = 255;
        s_hub.pad.rx = -30000, s_hub.pad.ry = 30000;
    }
    f->apply_settings(s.game);
    WaitPictures(45);
    {
        std::lock_guard g(s_hub.lock);
        const uint32_t v = s_hub.left & 0xFF;
        Check(s_hub.w == 384 && v && s_hub.left == (0xFF000000u | v * 0x010101u) && s_hub.right > 0xFF000000u && !(s_hub.right & 0xFFFF),
              "red and cyan: both eyes' light where both have some, red where only the left has");
        s_hub.pad.buttons = 0x0002 | 0x2000 | 0x0200; // down, B, right shoulder
        s_hub.pad.rt = 0, s_hub.pad.lt = 255;
        s_hub.pad.lx = -30000;
        s_hub.pad.rx = 30000, s_hub.pad.ry = -30000;
    }
    Bytes now = Read(save);
    // B 8, R 10h, L 20h, right cross up 40h, bit 1 always; left cross up 800h, Select 2000h, right cross left 4000h
    Check(now.size() == kSave && now[4] == (0x02 | 0x08 | 0x10 | 0x20 | 0x40) && now[5] == (0x08 | 0x20 | 0x40),
          "X is B, the right stick is the right cross, both shoulders, Select, and never left with right");
    WaitPictures(45);
    now = Read(save);
    // A 4, R 10h, L 20h, right cross right 80h; left cross left 200h and down 400h, right cross down 8000h
    Check(now.size() == kSave && now[4] == (0x02 | 0x04 | 0x10 | 0x20 | 0x80) && now[5] == (0x02 | 0x04 | 0x80), "B is A, the left stick is the left cross");
    s_hub.settings.clear();

    f->pause(s.game, 1);
    const uint64_t still = Pictures();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    Check(Pictures() <= still + 1 && f->state(s.game) == RA_STATE_PAUSED, "paused: no picture comes, but for one that had begun");
    f->pause(s.game, 0);
    Check(WaitPictures(3), "and goes on");

    f->reset(s.game);
    WaitPictures(40);
    s.Stop();
    now = Read(save);
    Check(now.size() == kSave && now[0] == 2, "reset starts the program again and keeps the cartridge's memory");
    Check(Has(Text(s_hub.game / kRetroMissedFile), family_game_hidden), "code that wasn't compiled is noted");
    Check(Has(s_hub.notices, "Playing without its compiled code: the game's code isn't built."), "the player hears that there is no compiled code");
    Session again;
    Check(again.Open(install), "opens again");
    again.Start();
    WaitPictures(20);
    again.Stop();
    now = Read(save);
    Check(now.size() == kSave && now[0] == 3, "the save is loaded");
    now.resize(0x2000); // as other programs keep it
    Write(save, now);
    {
        Session small;
        Check(small.Open(install), "opens with a save of 8 KB");
        small.Start();
        WaitPictures(20);
    }
    now = Read(save);
    Check(now.size() == kSave && now[0] == 4, "and reads it");

    // files that aren't games
    Session bad;
    const auto refused = [&](const char* name, const Bytes& file) {
        Write(root / name / kRetroGameFile, file);
        return !bad.Open(root / name) && Has(bad.error, "Virtual Boy game");
    };
    Check(refused("Sevens", Bytes(0x8000, 7)), "a file that isn't one");
    Check(refused("Byte", Bytes(1, 7)), "one byte");
    Bytes longer = Game();
    longer.push_back(0);
    Check(refused("Longer", longer), "a cartridge and a byte");
    Check(!bad.Open(root / "None") && Has(bad.error, "can't be read"), "no file at all");
}

// Which files are taken for cartridges (rom_games.cpp asks this too)
void Cartridges()
{
    const auto is = [](const Bytes& b) { return vb::IsCartridge(b.data(), b.size()); };
    const Bytes game = Game();
    Check(is(game) && vb::CartridgeTitle(game.data(), game.size()) == "RA TEST FAMILY", "a cartridge and its name");
    Bytes japanese = game;
    japanese[japanese.size() - 544] = 0x83;
    Check(is(japanese) && vb::CartridgeTitle(japanese.data(), japanese.size()).empty(), "a name that isn't plain letters");
    for (const size_t size : { 0, 1, 512, 0x10001, 0xC000 }) Check(!is(Bytes(size, 0x18)), "no cartridge has this size");
    Bytes big(size_t(1) << 25, 0x18);
    Check(!is(big), "nor 32 MB");
    big.resize(size_t(1) << 24);
    Check(is(big), "but 16 MB");
    for (const int fill : { 0x00, 0xFF, 0x20, 0x61 }) Check(!is(Bytes(0x10000, (uint8_t)fill)), "a file full of one byte");
    // a Visual Basic program, as UTF-8 and as UTF-16, of just the right size and cut at every place
    const std::string line = "Private Sub Form_Load()\r\n    MsgBox \"Hello, world!\", vbOKOnly ' 0123456789 ~{}[]\r\nEnd Sub\r\n";
    bool taken = false;
    for (size_t cut = 0; cut < line.size(); cut++)
    {
        Bytes text(4096), wide(4096);
        for (size_t i = 0; i < text.size(); i++) text[i] = (uint8_t)line[(i + cut) % line.size()];
        for (size_t i = 0; i < wide.size(); i += 2) wide[i] = (uint8_t)line[(i / 2 + cut) % line.size()];
        taken = taken || is(text) || is(wide) || !vb::IsText(text.data(), 512);
    }
    Check(!taken, "Visual Basic's .vb files aren't");
    Check(!vb::IsText(game.data(), 512) && !vb::IsText(game.data(), 0), "and a cartridge doesn't begin like a text");
    Check(!vb::IsText(Bytes(512, 0xFF).data(), 512) && !vb::IsText(Bytes(512).data(), 512), "even if it is empty there");
    // the first 16 bytes the processor runs, one instruction in each place, the rest filled with MOV r0, r0
    const auto first = [&](size_t at, uint16_t h) {
        Bytes b(1024);
        b[1008 + at] = (uint8_t)h, b[1009 + at] = (uint8_t)(h >> 8);
        return is(b);
    };
    Check(first(0, 0x1800) && first(14, 0x1800) && first(0, 0xA800) && first(12, 0xA800) && first(4, 0x8A00), "a jump anywhere in them");
    Check(!first(14, 0xA800), "but not one that is cut off");
    Check(!first(0, 0x9A00) && !first(0, 0x6800) && !first(0, 0x6C00), "nor a branch that never goes, HALT, or no instruction");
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
    const Result plain = Fast(root, Game(), "", 400), quick = Fast(root, Game(), VB_TEST_LIBRARY, 400);
    Check(plain.pictures == 400 && plain.seen == quick.seen && plain.sound == quick.sound && plain.heard == quick.heard && plain.save == quick.save &&
              !plain.save.empty(), "compiled code gives the same 400 pictures, sound and save as the interpreter");
    Check(quick.notices.empty(), "and nobody says it isn't used");
    // (when the time is up in the middle of a function, the interpreter goes on to the next place where it can be entered: about 1 %)
    Check(Share(quick.status) > 97 && Share(quick.status) < 100, "nearly all of the time went into compiled code, but not into the hidden routine");
    Check(quick.missed.size() > std::strlen(family_game_hidden) && Has(quick.missed, family_game_hidden) &&
              std::count(quick.missed.begin(), quick.missed.end(), '\n') < 8, "which is noted, and little else");
    Check(plain.status == "compiled 0.0 %", "without a library none");
    Bytes other = Game();
    other[0x9000] ^= 1; // (no code lies there)
    const Result foreign = Fast(root, other, VB_TEST_LIBRARY, 30);
    Check(foreign.pictures == 30 && Has(foreign.notices, "from another file") && foreign.status == "compiled 0.0 %", "another file's library isn't used");
    const Result old = Fast(root, Game(), VB_TEST_LIBRARY_OLD, 30);
    Check(old.pictures == 30 && Has(old.notices, "another version"), "nor another version's");
    // a game that changes only the last bytes of its 64 KB in every picture: the save at the end has the last picture's
    Bytes busy = Game();
    busy[family_game_busy] |= 1;
    s_hub.mash = false;   // (the buttons are kept too, in the first bytes)
    const Result high = Fast(root, busy, "", 1300); // (only after 1200 is it known that this memory never rests)
    s_hub.mash = true;
    Check(high.save.size() == kSave && high.save[0] == 1 && (high.save[0xFFF0] | high.save[0xFFF1] << 8) > 1280 && !high.save[8], "the whole of the cartridge's memory is watched for changes");
    s_hub.settings["vb.compiled"] = "0";
    const Result off = Fast(root, Game(), VB_TEST_LIBRARY, 400);
    Check(off.seen == plain.seen && off.status == "compiled 0.0 %" && Has(off.notices, "settings ask"), "nor when the settings say so");
    Check(off.missed.empty(), "and then nothing is noted as missing");
    s_hub.settings.clear();
    s_hub.mash = false;
    {
        s_hub.game = root / "Again";
        Write(s_hub.game / "game" / kRetroGameFile, Game());
        Session s;
        Check(s.Open(s_hub.game / "game", VB_TEST_LIBRARY), "opens with its library");
        s.Start();
        WaitPictures(10);
        s.family->reset(s.game);
        WaitPictures(40);
        s.Stop();
        char status[128] = {};
        s.family->status(s.game, status, sizeof(status));
        Check(Share(status) > 97, "after a reset the compiled code is used as before");
    }

    // The rate the family names is the console's: 48,000 pairs of sound a second
    const Result r = Fast(root, Game(), "", 600);
    const double sound = (double)r.sound / (double)r.pictures * 50.2734;
    Check(std::abs(sound - 48000) < 60, "50.27 pictures a second");
    if (std::abs(sound - 48000) >= 60) std::printf("  %.1f pairs a second\n", sound);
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
    // (a busy PC may be slower, and after a stall the kit makes up for 100 ms at most: 5 pictures in these 2 seconds)
    Check(seen < 50.27 + 5, "and never faster than that");
}

#ifdef __linux__
// The disk is full: no new save gets there whole. The old save stays, and the player hears it.
void FullDisk(const fs::path& root)
{
    s_hub.game = root / "Full";
    const fs::path save = s_hub.game / "saves" / "Full.sav";
    Write(s_hub.game / "game" / kRetroGameFile, Game());
    Bytes old(kSave, 0x55);
    old[0] = 9, old[1] = old[2] = old[3] = 0;
    Write(save, old);
    s_hub.notices.clear();
    Session s;
    Check(s.Open(s_hub.game / "game"), "a game opens");
    g_saveFileFailClose = [](const fs::path&) { return true; };   // (platform/save_file.h: as if the last bytes had not fitted)
    s.Start();
    WaitPictures(60);
    Check(Read(save) == old, "a full disk: the old save stays whole");
    {
        std::lock_guard g(s_hub.lock);
        Check(Has(s_hub.notices, "The game's save couldn't be written."), "and that is said");
    }
    g_saveFileFailClose = nullptr;   // room again
    s.Stop();
    const Bytes now = Read(save);
    Check(now.size() == old.size() && now[0] == 10 && now[kSave - 1] == 0x55, "with room again it is written after all");
}

// Ended in the middle of it, again and again: there is always a whole save, never an older one than before
void Ended(const fs::path& root)
{
    s_hub.game = root / "Ended";
    const fs::path save = s_hub.game / "saves" / "Ended.sav";
    Bytes busy = Game();
    busy[family_game_busy] |= 1; // the save changes in every picture
    Write(s_hub.game / "game" / kRetroGameFile, busy);
    Write(save, Bytes(kSave, 0));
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
            if (b.size() == kSave && b[0] > last) break;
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
        whole += b.size() == kSave;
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
    std::string file, library, missed, shot, pictures = "600";
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        if (a == "--mash") s_hub.mash = true;
        else if (a == "--play" && i + 1 < argc) file = argv[++i];
        else if (a == "--library" && i + 1 < argc) library = argv[++i];
        else if (a == "--pictures" && i + 1 < argc) pictures = argv[++i];
        else if (a == "--missed" && i + 1 < argc) missed = argv[++i];
        else if (a == "--shot" && i + 1 < argc) shot = argv[++i];
        else
        {
            std::printf("what is %s? (the usage stands at the top of tools/vb_test/family_main.cpp)\n", argv[i]);
            return 2;
        }
    }
    const fs::path root = OwnFolder(u8"recomparch_vb_play_");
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
            const Bytes save = Read(s_hub.game / "saves" / "Play.sav");
            uint64_t kept = 7;
            Sum(kept, save.data(), save.size());
            std::printf("%llu pictures %016llX, sound %llu %016llX loud %llu, save %016llX\n%.0f a second, %zu places missed\n%s%s",
                        (unsigned long long)s_hub.pictures, (unsigned long long)s_hub.seen, (unsigned long long)s_hub.sound,
                        (unsigned long long)s_hub.heard, (unsigned long long)s_hub.loud, (unsigned long long)kept, (double)s_hub.pictures / took,
                        (size_t)std::count(list.begin(), list.end(), '\n'), s_hub.log.c_str(), s_hub.notices.c_str());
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
    if (argc > 1) return Play(argc, argv);
    // (a folder with letters no single Windows code page has, as in a player's name)
    const fs::path root = OwnFolder(u8"recomparch_vb_family_test_é_ñ_ポ_");
#ifdef __linux__
    Ended(root); // (before there are threads: it forks)
#endif
    Cartridges();
    Family(root);
    Library(root);
#ifdef __linux__
    FullDisk(root);
#endif
    fs::remove_all(root);
    std::printf(s_failed ? "%d of %d checks FAILED\n" : "all Virtual Boy family tests passed (%d of %d failed)\n", s_failed, s_checks);
    return s_failed != 0;
}
