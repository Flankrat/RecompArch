// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_ps1_family_test: the PlayStation family as the hub drives it, with a made-up hub and our own small game
// (tools/tests/ps1/game.c): opening, pictures and sound coming out, buttons going in, the memory cards, reset and stop,
// files that aren't programs; a card that is being written when the game is stopped, reset or ended by force.
// Usage: recomparch_ps1_family_test [--play <game.psexe> [--library <file>] [--pictures N] [--shot <file.ppm>]]
//        recomparch_ps1_family_test --saves   (its own helper: plays and saves until it is ended)
//   --play: runs one program as fast as it goes and says what it did (for looking at a program)
#include "platform/save_file.h"
#include "../test_harness/second_self.h"
#include "ps1/ps1_family.h"
#include "retro/retro_family.h"
#include "../test_harness/run_folder.h"
#include "make_ps1_bios.h"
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
#include <random>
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
    bool never = false; // (the setting "Use my BIOS file")
    std::vector<uint8_t> bios;   // the player's file; empty: none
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
const char* Setting(const RaHost*, const char* key) { return !std::strcmp(key, "ps1.bios") ? (s_hub.never ? "never" : "auto") : !std::strcmp(key, "ps1.card2") ? (s_hub.two ? "1" : "0") : nullptr; }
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
    // a call that our own system doesn't have: the log says which one, once, with what it was asked. A(F0): no console has one there
    {
        const fs::path asks = s_hub.game / "game" / "ASKS";
        const uint32_t code[] = { 0x24041234, 0x24050002, 0x24060003, 0x24070004, 0x240A00A0, 0x0140F809, 0x240900F0,   // A(F0)(1234h, 2, 3, 4)
                                  0x08004000, 0 };                                                                      // again and again
        std::vector<uint8_t> exe(0x800 + 0x800);
        const auto put = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; i++) exe[at + i] = (uint8_t)(v >> 8 * i); };
        std::copy_n("PS-X EXE", 8, exe.begin());
        put(0x10, 0x80010000), put(0x18, 0x80010000), put(0x1C, 0x800), put(0x30, 0x801FFF00);
        for (size_t i = 0; i < std::size(code); i++) put(0x800 + 4 * i, code[i]);
        Write(asks / kRetroGameFile, exe);
        {
            std::lock_guard g(s_hub.lock);
            s_hub.log.clear();
        }
        {
            Session s;
            Check(s.Open(asks), "opens a program that asks for something nobody has");
            s.Start();
            Check(WaitPictures(30), "pictures come");
            s.Stop();
        }
        const std::string say = "doesn't have yet: A(F0) with 00001234 00000002 00000003 00000004, from 8001001C";
        const size_t at = s_hub.log.find(say);
        Check(at != std::string::npos && s_hub.log.find("doesn't have yet", at + say.size()) == std::string::npos, "the log says so, once");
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
// ---- a card that is being written when the game is stopped, reset or ended

// A program that saves all the time: one block of a card (64 sectors) with the turn's number in every word, then a rest of `rest` turns
// of an empty loop. Written here instruction by instruction, with the console's own calls for a card's sector
std::vector<uint8_t> Saver(uint32_t slot, uint32_t rest)
{
    constexpr uint32_t base = 0x80010000;
    std::vector<uint32_t> w;
    const auto pc = [&] { return base + 4 * (uint32_t)w.size(); };
    const auto i = [&](uint32_t op, uint32_t rs, uint32_t rt, uint32_t imm) { w.push_back(op << 26 | rs << 21 | rt << 16 | (imm & 0xFFFF)); };
    const auto r = [&](uint32_t fn, uint32_t rs, uint32_t rt, uint32_t rd) { w.push_back(rs << 21 | rt << 16 | rd << 11 | fn); };
    const auto nop = [&] { w.push_back(0); };
    const auto li = [&](uint32_t reg, uint32_t v) { i(15, 0, reg, v >> 16), i(13, reg, reg, v); };
    const auto branch = [&](uint32_t op, uint32_t a, uint32_t b, uint32_t to) { i(op, a, b, (to - pc() - 4) >> 2); };   // 4: equal, 5: not
    const auto call = [&](uint32_t n) { i(9, 0, 9, n), i(9, 0, 10, 0xB0), r(9, 10, 0, 31), nop(); };
    li(16, 0x80100000), li(17, 0);
    const uint32_t turn = pc();
    i(9, 17, 17, 1), i(9, 0, 8, 0);
    const uint32_t fill = pc();   // the sector: 128 bytes of the turn's number
    r(0x21, 16, 8, 9), i(43, 9, 17, 0), i(9, 8, 8, 4), i(10, 8, 9, 128), branch(5, 9, 0, fill), nop();
    i(9, 0, 19, 64);
    const uint32_t next = pc();
    call(0x50);                   // _new_card, then _card_write until it is taken, then _card_wait
    i(9, 0, 4, slot << 4), r(0x21, 19, 0, 5), r(0x21, 16, 0, 6), call(0x4E);
    branch(4, 2, 0, next), nop();
    i(9, 0, 4, slot), call(0x5D);
    i(9, 19, 19, 1), i(10, 19, 8, 128), branch(5, 8, 0, next), nop();
    li(8, rest);
    const uint32_t wait = pc();
    branch(5, 8, 0, wait), i(9, 8, 8, 0xFFFF);
    w.push_back(2u << 26 | (turn >> 2 & 0x3FFFFFF)), nop();

    std::vector<uint8_t> p(0x800 + (w.size() * 4 + 2047) / 2048 * 2048);
    std::memcpy(p.data(), "PS-X EXE", 8);
    const auto put = [&](size_t at, uint32_t x) { for (int k = 0; k < 4; k++) p[at + (size_t)k] = (uint8_t)(x >> 8 * k); };
    put(0x10, base), put(0x18, base), put(0x1C, (uint32_t)p.size() - 0x800), put(0x30, 0x801FFF00);
    for (size_t k = 0; k < w.size(); k++) put(0x800 + 4 * k, w[k]);
    return p;
}
// The turn whose block lies in this slot of the file. 0: none, or the file has no such card. -1: a mixture of two
int64_t Turn(const std::vector<uint8_t>& file, uint32_t slot)
{
    if (file.size() != (slot ? 0x40000u : 0x20000u)) return 0;
    const uint8_t* p = file.data() + slot * 0x20000 + 64 * 128;
    uint32_t n = 0;
    std::memcpy(&n, p, 4);
    for (uint32_t k = 0; k < 64 * 32; k++)
        if (std::memcmp(p + 4 * k, p, 4)) return -1;
    return n;
}
std::vector<uint8_t> SaveOnDisk()
{
    std::vector<uint8_t> d;
    SaveFile_Read(s_hub.game / "saves" / (s_hub.game.filename() += ".sav"), d);   // (opened so that it is in nobody's way)
    return d;
}
void Fast(bool on)
{
#ifdef _WIN32
    _putenv_s("RECOMP_RETRO_FAST", on ? "1" : "0");
#else
    setenv("RECOMP_RETRO_FAST", on ? "1" : "0", 1);
#endif
}

// The player's own BIOS file, with a made-up one (make_ps1_bios.h): which way a disc starts, and what the log says
void WithBios(const fs::path& root)
{
    using namespace make_ps1_disc;
    const std::string licence = "          Licensed  by          Sony Computer Entertainment Amer  ica ";
    s_hub.two = false;
    s_hub.game = root;
    const fs::path install = root / "game", image = install / "image" / "painter.iso", program = install / "image" / "free.iso";
    const auto put = [&](const fs::path& to, const std::string& text) {
        Data iso;
        for (const Data& s : Volume({ { "SYSTEM.CNF", Text("BOOT = cdrom:\\PAINT.EXE;1") }, { "PAINT.EXE", make_ps1_bios::Painter(0x2040F8) } }, text)) Add(iso, s);
        Write(to, iso);
    };
    put(image, licence);
    put(program, "");
    Ps1Family_SetBiosSource([](const std::string& letters, std::vector<uint8_t>& bios, std::string& said) {
        if (s_hub.bios.empty()) return false;
        bios = s_hub.bios;
        said = "the test's file for " + letters;
        return true;
    });
    // (the program is the disc's second file: its header in sector 21, the rest in 22)
    const std::vector<uint8_t> good = make_ps1_bios::Bios(22, 1), stuck = make_ps1_bios::Bios(22, 1, true);
    const auto play = [&](const fs::path& disc, bool reset) {
        s_hub.log.clear();
        s_hub.last.clear();
        Session s;
        if (!s.Open(install, "", disc)) return false;
        s.Start();
        bool ok = WaitPictures(650);
        if (reset) ok = ok && s.family->reset(s.game) == RA_OK && WaitPictures(650);
        s.Stop();
        return ok;
    };
    // (the picture is 350 wide, 320 of them the program's; the rest is black)
    const auto painted = [] {
        size_t points = 0;
        uint32_t colour = 0;
        for (const uint32_t v : s_hub.last)
            if (v & 0xFFFFFF) points += !points || v == colour, colour = v;
        return points == 320 * 240;
    };
    const auto said = [](const char* text) { return s_hub.log.find(text) != std::string::npos; };
    Fast(true);
    s_hub.bios = good;
    Check(play(image, false) && painted() && said("starts with the test's file for SCEA") && said("the player's BIOS, the processor is in the program, the picture is there"), "a disc starts through the player's BIOS");
    Check(play(image, true) && painted(), "and again after a reset");
    s_hub.bios = stuck;
    Check(play(image, false) && !painted() && said("the player's BIOS, the processor is in the BIOS, the picture is black, 0 sectors read"), "one that hangs: the log says where");
    s_hub.never = true;
    Check(play(image, false) && painted() && !said("test's file") && said("RecompArch's own system"), "Never: our own system starts the disc");
    s_hub.never = false;
    // (our own system's lists of its functions)
    s_hub.bios.clear();
    {
        const fs::path lists = install / "image" / "lists.iso";
        Data iso;
        for (const Data& s : Volume({ { "SYSTEM.CNF", Text("BOOT = cdrom:\\LISTS.EXE;1") }, { "LISTS.EXE", make_ps1_bios::Lists() } }, licence)) Add(iso, s);
        Write(lists, iso);
        Check(play(lists, false) && painted(), "a program can read, call, replace and write over the system's functions through their lists");
    }
    s_hub.bios = stuck;
    Check(play(program, false) && painted() && said("no licence text") && said("RecompArch's own system"), "homebrew's discs never use it");
    s_hub.bios.resize(1000);
    Check(play(image, false) && painted() && said("RecompArch's own system"), "a file of a wrong size isn't used");
    s_hub.bios = std::vector<uint8_t>(512 * 1024, 0xFF);
    Check(play(image, false) && !painted(), "one with nothing but FFh doesn't end the program");
    std::mt19937 random(7);
    for (auto& b : s_hub.bios) b = (uint8_t)random();
    Check(play(image, false), "nor does one of random bytes");
    s_hub.bios.clear();
    Check(play(image, false) && painted() && said("RecompArch's own system"), "without a file our own system starts the disc");
    Ps1Family_SetBiosSource(nullptr);
    Fast(false);
}

// This program a second time: plays what lies in the current folder until it is ended. The folder's name says which slot it is about
int PlayOn()
{
    s_hub.game = fs::current_path();
    s_hub.two = s_hub.game.filename() == "Slot2";
    Fast(true);
    Session s;
    if (s.Open(s_hub.game / "game")) s.Start(), std::this_thread::sleep_for(std::chrono::minutes(10));
    return 1;
}

void CardsWhole(const fs::path& root)
{
    std::mt19937 random(std::random_device{}());
    for (const uint32_t slot : { 0u, 1u })
    {
        const std::string which = slot ? " (slot 2)" : " (slot 1)";
        s_hub.two = slot != 0;
        s_hub.game = root / (slot ? "Slot2" : "Slot1");
        const fs::path install = s_hub.game / "game";
        Write(install / kRetroGameFile, Saver(slot, 24000000));   // (a rest of over a second)
        // stopped 24 times, some while paused or right after a reset. The console runs on until the block is through
        int64_t last = 0;
        int torn = 0, older = 0, none = 0;
        for (int n = 0; n < 24; n++)
        {
            Fast(n % 2 != 0);
            Session s;
            Check(s.Open(install), "a program that saves a card opens");
            s.Start();
            WaitPictures(20 + random() % 150);
            if (n % 4 == 1) s.family->pause(s.game, 1);
            if (n % 4 == 2) s.family->reset(s.game);
            s.Stop();
            const int64_t now = Turn(SaveOnDisk(), slot);
            torn += now < 0;
            none += now == 0 && last != 0;
            last = now;   // (the program counts from 1 at each start)
        }
        Check(torn == 0 && none == 0 && last > 0, ("stopped 24 times while a card is written: always a whole save" + which).c_str());

        // ended by force, 24 times
        torn = none = 0;
        for (int n = 0; n < 24; n++)
        {
            SecondSelf p("--saves", s_hub.game);
            std::this_thread::sleep_for(std::chrono::milliseconds(100 + random() % 700));
            older += !p.Runs();
            p.End();
            const int64_t now = Turn(SaveOnDisk(), slot);
            torn += now < 0, none += now == 0;
        }
        Check(torn == 0 && none == 0 && older == 0, ("ended by force 24 times: always a whole save" + which).c_str());

        // one that hardly rests between two saves is never through at Stop: the save from before stays, he is told
        constexpr uint32_t good = 1000000;   // (a number no turn has here)
        std::vector<uint8_t> file = SaveOnDisk();
        Check(file.size() == (slot ? 0x40000u : 0x20000u), ("the file holds the cards" + which).c_str());
        file.resize(slot ? 0x40000 : 0x20000);
        for (size_t k = 0; k < 64 * 128; k += 4) std::memcpy(&file[slot * 0x20000 + 64 * 128 + k], &good, 4);
        Write(s_hub.game / "saves" / (s_hub.game.filename() += ".sav"), file);
        Write(install / kRetroGameFile, Saver(slot, 1000));
        Fast(false);
        s_hub.log.clear();
        {
            Session s;
            s.Open(install);
            s.Start();
            WaitPictures(100);
            s.Stop();
        }
        Check(Turn(file, slot) == good && SaveOnDisk() == file && s_hub.log.find("still saving") != std::string::npos, ("a save that isn't through: the one from before stays" + which).c_str());
        int kept = 0;
        std::error_code none_there;
        for (const auto& e : fs::directory_iterator(s_hub.game / "save_backups", none_there)) kept += e.path().filename().string().starts_with("unfinished_");
        Check(kept == 1, ("and what there was of it is kept too" + which).c_str());
        // after a reset the game finds the save from before, not the half one; without a card in the file the second slot's is empty again
        if (slot)
        {
            fs::path one = s_hub.game / "saves" / "Slot2.sav";
            Write(one, std::vector<uint8_t>(file.begin(), file.begin() + 0x20000));
        }
        const std::vector<uint8_t> before = SaveOnDisk();
        Session s;
        s.Open(install);
        s_hub.log.clear();
        s.Start();
        WaitPictures(60);
        std::vector<uint8_t> card(0x20000);
        s.family->reset(s.game);
        for (int k = 0; k < 6000 && s_hub.log.find("reset\n") == std::string::npos; k++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        s.family->pause(s.game, 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        for (uint32_t k = 0; k < 1024; k++) ps1_machine_card_sector(slot, k, card.data() + 128 * k, false);
        // (the program has begun its next save by now: only blocks it doesn't write are compared, and the last sectors of the one it does)
        uint32_t end = 0;
        std::memcpy(&end, card.data() + 127 * 128, 4);
        Check(card[0] == 'M' && card[1] == 'C' && end == (slot ? 0u : good), ("a reset in the middle of a save: the card from before is in the console" + which).c_str());
        s.Stop();
        Check(SaveOnDisk() == before, ("and in the file" + which).c_str());
    }
    // the same program from a disc: its card follows the same rules
    {
        using namespace make_ps1_disc;
        s_hub.two = false;
        s_hub.game = root / "FromDisc";
        const fs::path install = s_hub.game / "game", image = install / "image" / "saver.iso";
        const auto put = [&](uint32_t rest) {
            Data iso;
            for (const Data& s : Volume({ { "SYSTEM.CNF", Text("BOOT = cdrom:\\SAVER.EXE;1") }, { "SAVER.EXE", Saver(0, rest) } })) Add(iso, s);
            Write(image, iso);
        };
        put(24000000);
        int64_t last = 0;
        int torn = 0, none = 0;
        for (int n = 0; n < 12; n++)
        {
            Fast(n % 2 != 0);
            Session s;
            Check(s.Open(install, "", image), "a disc with a program that saves opens");
            s.Start();
            WaitPictures(20 + random() % 150);
            if (n % 4 == 2) s.family->reset(s.game);
            s.Stop();
            const int64_t now = Turn(SaveOnDisk(), 0);
            torn += now < 0, none += now == 0 && last != 0, last = now;
        }
        Check(torn == 0 && none == 0 && last > 0, "a disc stopped 12 times while a card is written: always a whole save");
        const std::vector<uint8_t> before = SaveOnDisk();
        put(1000);   // (never through at Stop: the save from before stays)
        Fast(false);
        s_hub.log.clear();
        {
            Session s;
            s.Open(install, "", image);
            s.Start();
            WaitPictures(100);
            s.Stop();
        }
        Check(SaveOnDisk() == before && s_hub.log.find("still saving") != std::string::npos, "a disc's save that isn't through: the one from before stays");
    }
    s_hub.two = false;
    Fast(false);
}
}   // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && !std::strcmp(argv[1], "--saves")) return PlayOn();
    if (argc == 2 && !std::strcmp(argv[1], "--bios"))   // (only the part about the player's BIOS file)
    {
        WithBios(NewRunFolder("recomparch_ps1_bios") / "Painter");
        std::printf("%d checks, %d failed\n", s_checks, s_failed);
        return s_failed ? 1 : 0;
    }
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
    CardsWhole(NewRunFolder("recomparch_ps1_cards"));
    WithBios(NewRunFolder("recomparch_ps1_bios") / "Painter");
    std::printf("%d checks, %d failed\n", s_checks, s_failed);
    return s_failed ? 1 : 0;
}
