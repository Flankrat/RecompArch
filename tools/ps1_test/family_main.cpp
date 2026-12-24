// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_ps1_family_test: the PlayStation family as the hub drives it, with a made-up hub and our own small game
// (tools/tests/ps1/game.c): opening, pictures and sound coming out, buttons going in, the memory cards, reset and stop,
// files that aren't programs.
// Usage: recomparch_ps1_family_test [--play <game.psexe> [--library <file>] [--pictures N] [--shot <file.ppm>]]
//   --play: runs one program as fast as it goes and says what it did (for looking at a program)
#include "ps1/ps1_family.h"
#include "retro/retro_family.h"
#include "../test_harness/run_folder.h"
#include "make_ps1_disc.h"

extern "C"
{
#include "ps1/ps1_machine.h"
}

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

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
    uint32_t buttons = 0;
    bool two = false;   // (the setting for a second memory card)
    uint64_t pictures = 0, sound = 0, loud = 0;
    uint32_t rate = 0, w = 0, h = 0;
    std::vector<uint32_t> last;
    std::string log;
} s_hub;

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
const char* Setting(const RaHost*, const char* key) { return !std::strcmp(key, "ps1.card2") ? (s_hub.two ? "1" : "0") : nullptr; }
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
    *out = {};
    if (port) return RA_ERR_ARGS;
    out->connected = 1;
    out->buttons = (uint16_t)s_hub.buttons;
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

struct Session
{
    RaGame* game = nullptr;
    std::thread thread;
    char error[512] = {};
    const RaFamily* family = Ps1_Family(RA_FAMILY_ABI);

    bool Open(const fs::path& install, const std::string& library = "", const fs::path& image = {})
    {
        const std::string dir = Utf8(install), disc = Utf8(image);
        RaGameInfo info{};
        info.struct_size = sizeof(info);
        info.game_id = "PSX00000000";
        info.console = "ps1";
        info.core = "core_ps1";
        info.install_dir = dir.c_str();
        info.disc_image = disc.c_str();
        info.game_code_lib = library.c_str();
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

int Play(const fs::path& file, const std::string& library, int pictures, const char* shot)
{
    const fs::path root = NewRunFolder("recomparch_ps1_family_play");
    s_hub.game = root;
    Write(root / "game" / kRetroGameFile, Read(file));
    Session s;
    if (!s.Open(root / "game", library))
    {
        std::printf("can't be opened: %s\n", s.error);
        return 1;
    }
    const auto t0 = std::chrono::steady_clock::now();
    s.Start();
    const bool all = WaitPictures((uint64_t)pictures);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    char status[256] = {};
    s.family->status(s.game, status, sizeof(status));
    s.Stop();
    std::lock_guard g(s_hub.lock);
    std::vector<uint32_t> c = s_hub.last;
    std::sort(c.begin(), c.end());
    const size_t colours = (size_t)(std::unique(c.begin(), c.end()) - c.begin());
    std::printf("%s%llu pictures in %.1f s, %ux%u, %zu colours, %llu sound frames at %u, %llu loud, %s\n%s", all ? "" : "TOO SLOW: ",
                (unsigned long long)s_hub.pictures, took, s_hub.w, s_hub.h, colours, (unsigned long long)s_hub.sound, s_hub.rate,
                (unsigned long long)s_hub.loud, status, s_hub.log.c_str());
    if (shot)
    {
        std::ofstream o(shot, std::ios::binary);
        o << "P6 " << s_hub.w << " " << s_hub.h << " 255\n";
        for (uint32_t v : s_hub.last) o.put((char)(v >> 16)).put((char)(v >> 8)).put((char)v);
    }
    return all ? 0 : 1;
}

void Family()
{
    const fs::path root = NewRunFolder(u8"recomparch_ps1_family_test_\u0141\u03a9");   // (letters no single code page has)
    s_hub.game = root / "Stars";
    const fs::path install = s_hub.game / "game" / "PSX00000000";
    const std::vector<uint8_t> program = Read(PS1_TEST_PROGRAM);
    Check(program.size() > 0x800, "the test's program is there");
    Write(install / kRetroGameFile, program);

    const RaFamily* f = Ps1_Family(RA_FAMILY_ABI);
    Check(f && !Ps1_Family(RA_FAMILY_ABI + 1), "only this program's interface version");
    RaGameInfo other{};
    other.core = "core_gb";
    Check(f && !f->probe(&s_host, &other), "another console's game isn't its own");

    // left held, then right held: the basket is elsewhere, so the picture is another
    std::vector<uint32_t> left;
    for (const uint32_t side : { 0x0004u, 0x0008u })
    {
        s_hub.buttons = side;
        Session s;
        Check(s.Open(install), "opens a program");
        const uint64_t before = Pictures();
        s.Start();
        Check(WaitPictures(200), "pictures come");
        Check(f->reset(s.game) == RA_OK && WaitPictures(250), "and after a reset");
        s.Stop();
        Check(s_hub.pictures >= before + 450 && s_hub.w == 350 && s_hub.h == 240, "the picture's size");
        if (left.empty()) left = s_hub.last;
        else Check(left != s_hub.last, "the controller moves something");
    }
    Check(s_hub.rate == 44100 && s_hub.sound > 100000 && s_hub.loud > 1000, "sound comes with them");
    // the memory card: 128 KB that begin as every card does
    fs::path save;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(s_hub.game / "saves", ec))
        if (e.is_regular_file() && e.file_size() == 0x20000) save = e.path();
    const std::vector<uint8_t> card = save.empty() ? std::vector<uint8_t>() : Read(save);
    Check(card.size() == 0x20000 && card[0] == 'M' && card[1] == 'C', "the memory card is kept as a file");
    // the next start puts that file into the console before the game looks (it was once left out and written over)
    {
        s_hub.buttons = 0;
        {
            std::lock_guard g(s_hub.lock);
            s_hub.log.clear();
        }
        Session s;
        Check(s.Open(install), "opens again");
        s.Start();
        Check(WaitPictures(200), "pictures come the second time");
        s.Stop();
        std::lock_guard g(s_hub.lock);
        Check(s_hub.log.find("save loaded") != std::string::npos, "the second start loads the first one's memory card");
        const std::vector<uint8_t> again = Read(save);
        Check(card.size() == 0x20000 && again.size() == 0x20000 && std::equal(card.begin(), card.begin() + 0x800, again.begin()), "and keeps its files");
    }
    // the second slot: empty without the setting; with it a card that is kept behind the first in the same file, survives a reset and
    // a session without it, and comes back
    {
        std::vector<uint8_t> note(128, 0x5A), read(128);
        const auto sector = [&](unsigned slot, uint32_t n, bool write) { return ps1_machine_card_sector(slot, n, write ? note.data() : read.data(), write) != 0; };
        s_hub.two = false;
        {
            Session s;
            Check(s.Open(install) && !ps1_machine_card_here(1) && !sector(1, 100, true), "the second slot is empty");
        }
        Check(Read(save).size() == 0x20000, "and the file holds one card");
        s_hub.two = true;
        const std::vector<uint8_t> one = Read(save);
        {
            Session s;
            Check(s.Open(install) && ps1_machine_card_here(1) && ps1_machine_card_here(0), "the setting puts a second card in");
            Check(sector(1, 0, false) && read[0] == 'M' && read[1] == 'C', "a formatted one");
            Check(sector(1, 100, true), "that can be written to");
            s.Start();
            Check(WaitPictures(20) && f->reset(s.game) == RA_OK && WaitPictures(20), "and stays through a reset");
            s.Stop();
        }
        std::vector<uint8_t> both = Read(save);
        Check(both.size() == 0x40000 && std::equal(one.begin(), one.begin() + 0x800, both.begin()) && std::equal(note.begin(), note.end(), both.begin() + 0x20000 + 100 * 128),
              "the file holds both cards, the first one first");
        s_hub.two = false;
        {
            Session s;
            Check(s.Open(install) && !ps1_machine_card_here(1), "without the setting the slot is empty again");
            Check(sector(0, 200, true), "(the first card changes)");
            s.Start();
            Check(WaitPictures(20), "pictures come");
            s.Stop();
        }
        both = Read(save);
        Check(both.size() == 0x40000 && std::equal(note.begin(), note.end(), both.begin() + 200 * 128) && std::equal(note.begin(), note.end(), both.begin() + 0x20000 + 100 * 128),
              "but its card isn't lost");
        s_hub.two = true;
        {
            Session s;
            Check(s.Open(install) && sector(1, 100, false) && read == note, "and is there with the setting");
        }
        // a file of another size is no memory card: not used, and the player is told
        for (const size_t size : { (size_t)0x1FFFF, (size_t)0x30000, (size_t)0x40001 })
        {
            Write(save, std::vector<uint8_t>(size, 0x5A));
            Session s;
            Check(s.Open(install) && sector(1, 100, false) && read != note && sector(0, 0, false) && read[0] == 'M', "a file of another size isn't used");
        }
        s_hub.two = false;
        fs::remove(save);
    }
    // a program that has put its own handler where interrupts and faults go: they are its business, none of them ends it
    {
        const fs::path own = s_hub.game / "game" / "HANDLER";
        Write(own / kRetroGameFile, Read(PS1_TEST_HANDLER));
        {
            std::lock_guard g(s_hub.lock);
            s_hub.log.clear();
        }
        Session s;
        Check(s.Open(own), "opens a program with its own handler");
        s.Start();
        Check(WaitPictures(60), "pictures come");
        s.Stop();
        std::lock_guard g(s_hub.lock);
        Check(s_hub.log.find("the program stopped") == std::string::npos, "and its interrupts don't stop it");
    }
    // the same program from a disc, as the hub will hand one over: its image instead of a file
    {
        using namespace make_ps1_disc;
        const fs::path image = s_hub.game / "game" / "DISC" / "image" / u8"St\u00E4rs.cue";
        Data bin;
        uint64_t n = 0;
        for (const Data& s : Volume({ { "SYSTEM.CNF", Text("BOOT = cdrom:\\STARS.EXE;1") }, { "STARS.EXE", program } })) Add(bin, Whole(s, n++));
        Write(image.parent_path() / "stars.bin", bin);
        Write(image, Text("FILE \"stars.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n"));
        s_hub.buttons = 0x0008;
        const fs::path empty = s_hub.game / "game" / "DISC";
        {
            Session s;
            Check(s.Open(empty, "", image), "opens a disc");
            s.Start();
            Check(WaitPictures(250) && f->reset(s.game) == RA_OK && WaitPictures(250), "it plays, also after a reset");
            s.Stop();
            Check(s_hub.w == 350 && s_hub.h == 240 && std::any_of(s_hub.last.begin(), s_hub.last.end(), [](uint32_t v) { return (v & 0xFFFFFF) != 0; }), "and draws");
        }
        {
            const fs::path named = empty / "image" / kRetroGameFile;   // (the player's image may have the name of a one-file game's file)
            Write(named, bin);
            Session s;
            Check(s.Open(empty, "", named), "opens an image called rom.bin");
            s.Close();
            fs::remove(named);
        }
        Session s;
        Check(!s.Open(empty) && s.error[0], "an install without a file or an image is refused");
        bin.resize(bin.size() / 40);
        Write(image.parent_path() / "stars.bin", bin);
        Check(!s.Open(empty, "", image) && s.error[0], "and so is a disc that is cut off");
        fs::remove(save);
    }
    // files that aren't programs, or only the start of one: a sentence for the player, no crash
    for (const size_t cut : { (size_t)0, (size_t)100, (size_t)0x800, program.size() / 2 })
    {
        Write(install / kRetroGameFile, { program.begin(), program.begin() + (std::ptrdiff_t)std::min(cut, program.size()) });
        Session s;
        Check(!s.Open(install) && s.error[0], "a program that is cut off is refused");
    }
    for (size_t at = 0x10; at < 0x38; at++)
    {
        std::vector<uint8_t> bad = program;
        bad[at] = bad[at ^ 1] = 0xFF;
        Write(install / kRetroGameFile, bad);
        Session s;
        if (!s.Open(install)) { Check(s.error[0] != 0, "a damaged header has a reason"); continue; }
        s.Start();
        Check(WaitPictures(3), "a damaged program doesn't stop the console");
        s.Stop();
    }
    fs::remove_all(root, ec);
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
#ifdef _WIN32
    _putenv_s("RECOMP_RETRO_FAST", "1");   // (no waiting for real time)
#else
    setenv("RECOMP_RETRO_FAST", "1", 1);
#endif
    if (play) return Play(play, library, pictures, shot);
    Family();
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
