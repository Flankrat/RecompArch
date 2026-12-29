// SPDX-License-Identifier: GPL-3.0-or-later
//
// The I/O processor's side (runtime/ps2/iop.h): packets put together here, as the libraries for the main processor send them.
#include "ps2/iop.h"
#include "ps2_disc.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

void Check(bool ok, const std::string& what);

namespace
{
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using Words = std::vector<uint32_t>;
constexpr uint32_t FILES = 0x80000001, MEMORY = 0x80000003, LOADER = 0x80000006, OLD_PAD = 0x8000010F, PAD = 0x80000100, CARD = 0x80000400;

struct Bench
{
    Bytes main = Bytes(1u << 20);
    iop::Side io;
    std::string printed;
    iop::Pad player;
    std::vector<std::string> motors;
    Bench()
    {
        io.read_main = [this](uint32_t a, void* out, uint32_t n) { return a < main.size() && n <= main.size() - a ? std::memcpy(out, &main[a], n), true : false; };
        io.write_main = [this](uint32_t a, const void* in, uint32_t n) { return a < main.size() && n <= main.size() - a ? std::memcpy(&main[a], in, n), true : false; };
        io.print = [this](std::string_view t) { printed += t; };
        io.pad = [this](int port) { return port ? iop::Pad{} : player; };
        io.rumble = [this](int port, bool small, uint8_t big) { motors.push_back(std::to_string(port) + (small ? "+" : "-") + std::to_string(big)); };
    }
    uint32_t At(uint32_t a) const { uint32_t v; std::memcpy(&v, &main[a], 4); return v; }
    void Put(uint32_t a, uint32_t v) { std::memcpy(&main[a], &v, 4); }
    void Send(Words w)
    {
        w.resize(16);
        Check(io.Receive(iop::Side::PACKETS, w.data(), 64, true), "a packet arrives");
    }
    Words Answer()
    {
        Words w(16);
        if (io.to_main.empty())
            return w;
        w = io.to_main.front(), w.resize(16);
        io.to_main.pop_front();
        return w;
    }
    uint32_t buffer = 0;
    uint32_t Bind(uint32_t service)
    {
        Send({64, 0, 0x80000009, 0, 0x1234, 0x5678, 9, 0xC1, service});
        const Words w = Answer();
        Check(w[2] == 0x80000008 && w[4] == 0x1234 && w[5] == 0x5678 && w[6] == 9 && w[7] == 0xC1 && w[8] == 0x80000009 && !w[9] == !w[10], "the answer to a search");
        return buffer = w[10], w[9];
    }
    // The answer is put at 0x80000 of the main memory; gives its first word.
    uint32_t Call(uint32_t server, uint32_t function, const Bytes& sent, uint32_t back = 128, bool wait = true)
    {
        io.Receive(buffer ? buffer : 0x2000, sent.data(), (uint32_t)sent.size(), false);
        Send({64, 0, 0x8000000A, 0, 0x1234, 0x7F000, 9, 0xC1, function, (uint32_t)sent.size(), 0x80000, back, wait, server});
        const Words w = Answer();
        Check(wait ? w[2] == 0x80000008 && w[7] == 0xC1 && w[8] == 0x8000000A : !w[2], "the answer to a call");
        return At(0x80000);
    }
    uint32_t Word(uint32_t n) const { return At(0x80000 + n * 4); }
};
Bytes Sent(const Words& w, const std::string& text = "", size_t size = 0)
{
    Bytes b(w.size() * 4);
    if (!w.empty())
        std::memcpy(b.data(), w.data(), b.size());
    b.insert(b.end(), text.begin(), text.end()), b.push_back(0);
    if (b.size() < size)
        b.resize(size);
    return b;
}
constexpr uint32_t Minus(int32_t v) { return (uint32_t)-v; }

void TestWire()
{
    Bench b;
    Check(!b.io.main_packets, "nobody listens yet");
    b.Send({20, 0, 0x80000002, 0, 0x9000});
    Check(b.io.main_packets == 0x9000 && b.io.to_main.empty(), "where the main processor listens");
    b.Send({20, 0, 0x80000000, 0, 0xA000});
    b.Send({16, 0, 0x80000002, 1});
    const Words w = b.Answer();
    Check(b.io.main_packets == 0xA000 && w[0] == 24 && w[2] == 0x80000001 && w[4] == 0 && w[5] == 1, "calls are ready");
    Check(b.Bind(0x80000777) == 0 && b.io.missing == std::vector<std::string>{"service 0x80000777"}, "a service nobody has");
    Check(b.Bind(PAD) == 0 && b.Bind(OLD_PAD) == 0 && b.Bind(CARD) == 0, "pads and cards need their module");
    // Memory of this side, and getting it back.
    const uint32_t m = b.Bind(MEMORY);
    const uint32_t one = b.Call(m, 1, Sent({100})), two = b.Call(m, 1, Sent({1000}));
    Check(one && two == one + 256 && b.Call(m, 2, Sent({one})) == 0 && b.Call(m, 2, Sent({one})) == ~0u && b.Call(m, 1, Sent({200})) == one && b.Call(m, 1, Sent({3u << 20})) == 0 && b.Call(m, 1, Sent({300})) == two + 1024, "memory is given out, taken back and given out again");
    const uint32_t v = 0x11223344;
    Check(b.io.Receive(two, &v, 4, false) && !b.io.Receive((2u << 20) - 2, &v, 4, false) && !b.io.Receive(0x1FFFFFF0, &v, 4, false), "transfers stay in memory");
    b.Send({64, 0, 0x8000000C, 0, 0x1234, 0x5678, 9, 0xC2, two, 0x100, 4});
    Check(b.At(0x100) == v && b.Answer()[8] == 0x8000000C, "its memory for the main processor");
    b.Send({64, 0, 0x8000000C, 0, 0x1234, 0x5678, 9, 0xC2, (2u << 20) - 4, 0x100, 400});
    Check(b.At(0x100) == v && b.Answer()[8] == 0x8000000C, "not what lies behind it");
    const uint32_t l = b.Bind(LOADER);
    Check(b.Call(l, 2, Sent({two, 1, 0xBEEF})) == 0 && b.Call(l, 3, Sent({two, 2})) == 0x1122BEEF && b.Call(l, 3, Sent({two + 1, 0})) == 0xBE && b.Call(l, 3, Sent({0x1FFFFFF, 2})) == 0, "single values");
    b.Put(0x80004, 0x77777777);
    Check(b.Call(l, 3, Sent({two, 2}), 4) == 0x1122BEEF && b.At(0x80004) == 0x77777777, "an answer no longer than asked for");
    // A call nobody waits for: only the packet is given back.
    b.Put(0x7F010, 77), b.Put(0x7F018, 77);
    b.Call(l, 3, Sent({two, 2}), 4, false);
    Check(b.At(0x7F010) == 0 && b.At(0x7F018) == 0 && b.io.to_main.empty(), "a call without an answer");
    b.Send({64, 0, 0x80000055});
    Check(b.io.missing.back() == "order 0x80000055", "an unknown order is written down");
    b.Send({64, 0, 0x8000000A, 0, 0, 0, 9, 0, 1, 0xFFFFFFFF, 0xFFFFFF00, 0xFFFFFFFF, 1, l}); // sizes from nowhere
    b.io.to_main.clear();
}

void TestModules(const fs::path& at)
{
    Bench b;
    b.io.folder = at;
    const uint32_t l = b.Bind(LOADER);
    const auto load = [&](const char* name) { return (int32_t)b.Call(l, 0, Sent({0, 0}, name, 512)); };
    Check(load("rom0:SIO2MAN") > 0 && load("rom0:PADMAN") > 0 && b.Bind(OLD_PAD) && b.Bind(0x8000011F) && !b.Bind(PAD), "the older pad module");
    const auto there = [&](const char* name) { return (int32_t)b.Call(l, 9, Sent({0, 0}, name, 260)); };
    const bool early = there("xpadman") >= 0;
    const int32_t newer = load("rom0:XPADMAN");
    Check(newer > 0 && b.Bind(PAD) && b.Bind(0x80000101), "the newer one");
    // (a bought game asks for the cards' module by its name, and never starts its card library when the answer is no)
    Check(!early && there("xpadman") == newer && there("sio2man") >= 0 && there("sio2man") != newer && there("mcserv") < 0, "a module of the console's own is found by its name once it is loaded, not before");
    Check(load("rom0:NOSUCH") == -203 && load("host:none.irx") == -203 && load("host:text.txt") == -200, "modules that aren't there, or aren't modules");
    Check(std::count(b.io.missing.begin(), b.io.missing.end(), "module rom0:NOSUCH") == 1, "a module we don't know is written down");
    {   // review of #159, 1: a file loaded from the card is read whole and its card file closed again (a card has only five)
        std::string why;
        ps2::MemoryCard& card = b.io.card[0];
        card.Insert(at / "modules.ps2", why);
        const int32_t x = card.Open("/x.irx", ps2::MemoryCard::READ | ps2::MemoryCard::WRITE | ps2::MemoryCard::CREATE);
        card.Write(x, "not a module", 12), card.Close(x);
        bool all = true;
        for (int n = 0; n < 6; n++)
            all &= load("mc0:/x.irx") == -200;
        const int32_t save = card.Open("/save", ps2::MemoryCard::READ | ps2::MemoryCard::WRITE | ps2::MemoryCard::CREATE);
        Check(all && save >= 0 && card.Close(save) == 0, "six loads from the card: each one read (not a module), and a save still opens: " + std::to_string(save));
    }
    b.Send({64, 0, 0x80000003, 0, 0, 0});
    Check(b.Bind(PAD) == 0 && b.Bind(LOADER) != 0 && b.io.to_main.empty(), "a restart forgets the modules");
}

void TestFiles(const fs::path& at)
{
    Bench b;
    b.io.folder = at / "game";
    fs::create_directories(at / "game" / "Data");
    Bytes big(5000);
    for (size_t n = 0; n < big.size(); n++)
        big[n] = (uint8_t)(n * 7);
    std::ofstream(at / "game" / "Data" / "Big.Bin", std::ios::binary).write((const char*)big.data(), (std::streamsize)big.size());
    std::ofstream(at / "game" / "a.txt") << "small";
    std::ofstream(at / "secret.txt") << "secret";
    std::string why;
    b.io.card[0].Insert(at / "files.ps2", why);
    const uint32_t f = b.Bind(FILES);
    const auto open = [&](const std::string& name, uint32_t flags = 1) { return (int32_t)b.Call(f, 0, Sent({flags}, name, 260)); };
    const int32_t x = open("cdrom0:\\DATA\\BIG.BIN;1");
    Check(x >= 3 && open("host:Data/Big.Bin") > x && open("a.txt") >= 0 && open("host:/a.txt") >= 0, "files of the program's folder");
    b.Put(0x3000, 9), b.Put(0x3004, 9);
    Check(b.Call(f, 2, Sent({(uint32_t)x, 0x1001, 3000, 0x3000})) == 3000 && !std::memcmp(&b.main[0x1001], big.data(), 3000) && b.At(0x3000) == 0 && b.At(0x3004) == 0, "reads to any address");
    Check(b.Call(f, 4, Sent({(uint32_t)x, 0, 2})) == 5000 && b.Call(f, 4, Sent({(uint32_t)x, Minus(10), 1})) == 4990 && b.Call(f, 2, Sent({(uint32_t)x, 0x1000, 3000, 0})) == 10 && b.main[0x1000] == big[4990] &&
              b.Call(f, 2, Sent({(uint32_t)x, 0x1000, 3000, 0})) == 0, "places in a file");
    Check(b.Call(f, 4, Sent({(uint32_t)x, Minus(1), 0})) == Minus(22) && b.Call(f, 4, Sent({(uint32_t)x, 0, 0})) == 0 && b.Call(f, 2, Sent({(uint32_t)x, 0xFFFFF, 100, 0})) == Minus(22), "wrong places");
    Check(b.Call(f, 1, Sent({(uint32_t)x})) == 0 && b.Call(f, 1, Sent({(uint32_t)x})) == Minus(9) && b.Call(f, 2, Sent({(uint32_t)x, 0x1000, 1, 0})) == Minus(9) && b.Call(f, 2, Sent({99, 0x1000, 1, 0})) == Minus(9), "a closed file");
    for (const char* name : {"host:../secret.txt", "host:Data/../../secret.txt", "cdrom0:\\..\\SECRET.TXT;1", "../secret.txt", "host:Data/C:/secret.txt", "none.txt", "host:a.txt/b"})
        Check(open(name) == -2, std::string("not to be had: ") + name);
#if !defined(_WIN32)
    fs::create_symlink(at / "secret.txt", at / "game" / "link.txt");
    fs::create_symlink(at, at / "game" / "way");
    fs::create_symlink(at / "game" / "a.txt", at / "game" / "inside.txt");
    Check(open("host:link.txt") == -2 && open("host:way/secret.txt") == -2 && open("host:inside.txt") >= 0, "links don't lead out");
#endif
    Check(open("host:new.txt", 0x202) == -30 && open("host:a.txt", 3) == -30 && open("host:a.txt", 0x201) == -30 && open("host:a.txt", 0x401) == -30 && !fs::exists(at / "game" / "new.txt") && b.Call(f, 6, Sent({}, "host:a.txt", 256)) == Minus(30) && fs::exists(at / "game" / "a.txt"), "the folder is only read");
    Check(open("host:Data") == -21 && open("usb0:x") == -19 && open("mc5:x") == -19 && b.io.missing == std::vector<std::string>{"device usb", "device mc"}, "folders and devices");
    // The version text: ours, with the region asked for.
    b.io.region = 'E';
    const int32_t r = open("rom0:ROMVER");
    Check(b.Call(f, 2, Sent({(uint32_t)r, 0x1000, 64, 0})) == 16 && b.main[0x1004] == 'E' && b.main[0x1005] == 'C' && open("rom0:KANJI") == -2, "the version text");
    const uint32_t m = b.Bind(MEMORY), place = b.Call(m, 1, Sent({256}));
    Check(b.Call(m, 3, Sent({place}, "rom:ROMVER", 256)) == 0 && b.Call(m, 3, Sent({place}, "host:none", 256)) == ~0u, "a file into this side's memory");
    b.Bind(FILES);
    // Text.
    std::memcpy(&b.main[0x2000], "Hello, console\n", 15);
    Bytes text = Sent({1, 0x2000, 15, 5}, "Hello", 32);
    Check(b.Call(f, 3, text) == 15 && b.printed == "Hello, console\n", "text comes out once");
    // The card through the same calls.
    Check(b.Call(f, 7, Sent({}, "mc0:SAVE", 256)) == 0 && b.Call(f, 7, Sent({}, "mc0:SAVE", 256)) == Minus(2), "a folder on the card");
    const int32_t c = open("mc0:SAVE/one", 0x203);
    Check(c >= 3 && b.Call(f, 3, Sent({(uint32_t)c, 0x2003, 12, 12}, "lo, console\n", 32)) == 12 && b.Call(f, 4, Sent({(uint32_t)c, 1, 0})) == 1 && b.Call(f, 2, Sent({(uint32_t)c, 0x4000, 99, 0})) == 11 && !std::memcmp(&b.main[0x4000], "o, console\n", 11) &&
              b.Call(f, 1, Sent({(uint32_t)c})) == 0 && fs::exists(at / "files.ps2"), "a file on the card");
    const int32_t more = open("mc0:SAVE/one", 0x102);
    Check(b.Call(f, 3, Sent({(uint32_t)more, 0x2000, 5, 0})) == 5 && b.Call(f, 1, Sent({(uint32_t)more})) == 0 && b.Call(f, 12, Sent({0x5000}, "mc0:SAVE/one", 260)) == 0 && b.At(0x5000) == 0x8497 && b.At(0x5008) == 17, "written on at its end");
    {   // The first bytes of a write come in the packet (the transfer can't do them), the rest from memory behind them.
        const int32_t e = open("mc0:SAVE/two", 0x203);
        Check(b.Call(f, 3, Sent({(uint32_t)e, 0x2000, 5, 3}, "abc", 32)) == 5 && b.Call(f, 4, Sent({(uint32_t)e, 0, 0})) == 0 && b.Call(f, 2, Sent({(uint32_t)e, 0x4100, 9, 0})) == 5 &&
                  !std::memcmp(&b.main[0x4100], "abclo", 5) && b.Call(f, 1, Sent({(uint32_t)e})) == 0 && b.Call(f, 6, Sent({}, "mc0:SAVE/two", 256)) == 0, "the early bytes of a write come from the packet");
    }
    Check(open("mc0:SAVE/one", 0xA03) == -17 && b.Call(f, 8, Sent({}, "mc0:SAVE", 256)) == Minus(90) && b.Call(f, 12, Sent({0x5000}, "a.txt", 260)) == 0 && b.At(0x5000) == 0x15 && b.At(0x5008) == 5 && b.Call(f, 12, Sent({0x5000}, "b.txt", 260)) == Minus(2), "what is there about a name");
    // Folders, one entry after the other.
    const auto names = [&](const std::string& folder) {
        const uint32_t d = b.Call(f, 9, Sent({}, folder, 256));
        std::string all;
        while ((int32_t)d >= 0 && b.Call(f, 11, Sent({d, 0x6000})) == 1)
            all += std::string((const char*)&b.main[0x6000 + 40]) + (b.At(0x6000) & 0x20 ? "/ " : " ");
        return b.Call(f, 10, Sent({d})), all;
    };
    Check(names("mc0:SAVE") == "./ ../ one " && names("mc0:").ends_with("SAVE/ ") && names("host:Data") == "Big.Bin " && names("host:").starts_with("Data/ a.txt ") && names("host:none").empty(), "lists of folders");
    Check(b.Call(f, 6, Sent({}, "mc0:SAVE/one", 256)) == 0 && b.Call(f, 8, Sent({}, "mc0:SAVE", 256)) == 0 && b.Call(f, 14, Sent({}, "mc0:", 256)) == 0 && b.Call(f, 14, Sent({}, "mc1:", 256)) == Minus(19), "away with them");
    int last = 0;
    for (int n = 0; n < 40; n++)
        last = open("a.txt");
    Check(last == -24, "not without end");
}

// A disc in the drive: its files through the file service, and the drive's own calls (runtime/ps2/iop_disc.cpp).
void TestDisc(const fs::path& at)
{
    Bytes big(70000 * 3);
    for (size_t n = 0; n < big.size(); n++)
        big[n] = (uint8_t)(n * 7 + n / 2048);
    const Bytes iso = ps2_disc::Iso({{"SYSTEM.CNF;1", ps2_disc::SystemCnf()}, {"DATA/BIG.BIN;1", big}, {"DATA/NOTE.TXT;1", ps2_disc::Text("no module")},
                                     {"PIECES.BIN;1", Bytes(2048), 0x80}, {"EMPTY.;1", {}}}, 400);
    constexpr uint32_t BIG = 27, NCMD = 0x80000595, SCMD = 0x80000593; // (BIG: the sector behind SYSTEM.CNF's)
    Bench b;
    const auto disc = std::make_shared<ps2_disc::Disc>(iso);
    b.io.disc = disc, b.io.folder = at / "game"; // (the folder has other files under cdrom0: when there is no disc)
    const uint32_t f = b.Bind(FILES);
    const auto open = [&](const std::string& name, uint32_t flags = 1) { return (int32_t)b.Call(f, 0, Sent({flags}, name, 260)); };
    const int32_t x = open("cdrom0:\\DATA\\BIG.BIN;1");
    Check(x >= 3 && open("cdrom0:/data/big.bin") > x && open("DATA/BIG.BIN") > x && open("cdrom0:\\EMPTY.;1") > x && open("cdrom0:\\\\DATA\\\\NOTE.TXT;1") > x, "disc: files by name");
    Check(b.Call(f, 4, Sent({b.Call(f, 0, Sent({1}, "DATA/BIG.BIN", 260)), 0, 2})) == big.size(), "disc: a name without a device is the disc's");
    for (const auto& [from, size] : {std::pair{0u, 100u}, {100u, 2000u}, {2047u, 2u}, {2048u, 2048u}, {5001u, 150000u}, {209990u, 100u}, {210000u, 5u}, {300000u, 5u}})
    {
        const uint32_t want = from < big.size() ? std::min<uint32_t>(size, (uint32_t)big.size() - from) : 0;
        Check(b.Call(f, 4, Sent({(uint32_t)x, from, 0})) == from && b.Call(f, 2, Sent({(uint32_t)x, 0x1001, size, 0})) == want && !std::memcmp(&b.main[0x1001], big.data() + (want ? from : 0), want),
              "disc: " + std::to_string(size) + " bytes from " + std::to_string(from));
    }
    Check(b.Call(f, 4, Sent({(uint32_t)x, 0, 2})) == big.size() && b.Call(f, 1, Sent({(uint32_t)x})) == 0 && b.Call(f, 2, Sent({(uint32_t)x, 0x1000, 1, 0})) == Minus(9), "disc: the end, and a closed file");
    Check(open("cdrom0:\\NONE.BIN;1") == -2 && open("cdrom0:\\..\\SYSTEM.CNF;1") == -2 && open("cdrom0:\\DATA") == -21 && open("cdrom0:\\SYSTEM.CNF;1", 0x202) == -30 && open("cdfs:/SYSTEM.CNF") == -19,
          "disc: what can't be opened");
    Check(open("cdrom0:\\PIECES.BIN;1") == -5 && b.io.missing.back().find("several pieces") != std::string::npos, "disc: a file in pieces is refused in words");
    Check(b.Call(f, 12, Sent({0x5000}, "cdrom0:\\DATA\\BIG.BIN;1", 260)) == 0 && b.At(0x5000) == 0x15 && b.At(0x5008) == big.size() && b.Call(f, 12, Sent({0x5000}, "cdrom0:\\DATA", 260)) == 0 && b.At(0x5000) == 0x25,
          "disc: what is there about a name");
    const auto names = [&](const std::string& folder) {
        const uint32_t d = b.Call(f, 9, Sent({}, folder, 256));
        std::string all;
        while ((int32_t)d >= 0 && b.Call(f, 11, Sent({d, 0x6000})) == 1)
            all += std::string((const char*)&b.main[0x6000 + 40]) + (b.At(0x6000) & 0x20 ? "/ " : " ");
        return b.Call(f, 10, Sent({d})), all;
    };
    Check(names("cdrom0:\\DATA") == "BIG.BIN NOTE.TXT " && names("cdrom0:\\") == "DATA/ SYSTEM.CNF PIECES.BIN EMPTY " && names("cdrom0:\\SYSTEM.CNF;1").empty(), "disc: lists: " + names("cdrom0:\\"));
    disc->bad = BIG + 3;
    const int32_t y = open("cdrom0:\\DATA\\BIG.BIN;1");
    Check(b.Call(f, 2, Sent({(uint32_t)y, 0x1000, 2048 * 3, 0})) == 2048 * 3 && b.Call(f, 2, Sent({(uint32_t)y, 0x1000, 10, 0})) == Minus(5) && b.io.missing.back().find("sectors from 30") == 0, "disc: a damaged place");
    disc->bad = ~0ull;
    const uint32_t l = b.Bind(LOADER);
    Check((int32_t)b.Call(l, 0, Sent({0, 0}, "cdrom0:\\DATA\\NOTE.TXT;1", 512)) == -200 && (int32_t)b.Call(l, 0, Sent({0, 0}, "cdrom0:\\DATA\\NONE.IRX;1", 512)) == -203 && b.io.foreign.empty(), "disc: modules");

    // --- the drive ---
    const uint32_t n = b.Bind(NCMD), s = b.Bind(SCMD);
    Check(n && s && b.Bind(0x80000592) && b.Call(b.Bind(0x80000592), 0, Sent({0})) == 0 && b.Word(1) == 0 && b.Word(2) == 0, "drive: it begins");
    Check(b.Call(b.Bind(0x8000059A), 0, Sent({0})) == 2 && b.Call(b.Bind(0x8000059C), 0, Sent({1})) == 2 && b.Call(n, 0x0E, {}) == 2, "drive: ready");
    const auto read = [&](uint32_t function, uint32_t sector, uint32_t count, uint32_t pattern, uint32_t to = 0x10000) {
        std::memset(&b.main[0x3000], 0xEE, 256);
        b.Call(n, function, Sent({sector, count, to, pattern << 16 | 5, 0x3000, 0x3080}), 0);
        return b.Call(s, 4, {});
    };
    const auto ends = [&] { return std::all_of(&b.main[0x3000], &b.main[0x3030], [](uint8_t v) { return !v; }) && b.main[0x3030] == 0xEE; }; // 48 bytes and no more
    Check(read(1, BIG, 80, 0) == 0 && !std::memcmp(&b.main[0x10000], big.data(), 80 * 2048) && b.At(0x3080) == 80 * 2048 && ends(), "drive: sectors");
    Check(read(1, BIG + 1, 2, 2) == 0 && b.main[0x10003] == 2 && !std::memcmp(&b.main[0x10000 + 12], &big[2048], 2048) && !std::memcmp(&b.main[0x10000 + 2340 + 12], &big[4096], 2048) && b.At(0x3080) == 4680, "drive: with their heads");
    Check(read(1, BIG + 1, 1, 1) == 0 && !std::memcmp(&b.main[0x10000], &big[2048], 2048) && b.At(0x3080) == 2328, "drive: film sectors");
    Check(read(1, 399, 2, 0) == 0x30 && b.At(0x3080) == 0 && read(1, 0xFFFFFFFF, 2, 0) == 0x30 && read(1, 0, 0xFFFFFFFF, 0) == 0x22 && read(1, 0, 1, 0, 0xFFFFF) == 0x22 && read(1, 0, 1, 0) == 0, "drive: wrong places");
    Check(read(2, 0, 0, 0) == 0 && ends() && read(2, 0, 1, 1) == 0x10, "drive: no music at all, and music with subchannels");
    Check(read(2, 0, 0, 1) == 0, "drive: no music at all is no error, whatever is asked beside it");
    b.main[0x20000] = 1;
    Check(b.Call(n, 0x0D, Sent({BIG, 1, 0x9000, 0, 0, 0}), 0) == b.At(0x80000), "drive: into the other side's memory");
    b.Send({64, 0, 0x8000000C, 0, 0x1234, 0x5678, 9, 0xC2, 0x9000, 0x20000, 2048}), b.Answer();
    Check(!std::memcmp(&b.main[0x20000], big.data(), 2048), "drive: and it is there");
    Bytes chain = Sent({BIG, 1, 0x10000, BIG + 5, 2, 0x12000, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF}, "", 66 * 12);
    const uint32_t way[2] = {0, 0x3080};
    std::memcpy(&chain[65 * 12], way, 8);
    b.Call(n, 0x0F, chain, 0);
    Check(b.Call(s, 4, {}) == 0 && !std::memcmp(&b.main[0x10000], big.data(), 2048) && !std::memcmp(&b.main[0x12000], &big[5 * 2048], 4096) && b.At(0x3080) == 3 * 2048, "drive: a list of reads");
    // The list goes on until something fails; a place with its lowest bit set is on the other side; the form counts for all of them.
    const auto list = [&](std::initializer_list<uint32_t> w, uint32_t form) {
        Bytes l = Sent(w, "", 66 * 12);
        const uint32_t how[2] = {form << 16, 0x3080};
        std::memcpy(&l[65 * 12], how, 8);
        b.Call(n, 0x0F, l, 0);
        return b.Call(s, 4, {});
    };
    std::memset(&b.main[0x10000], 0xEE, 0x3000);
    Check(list({BIG, 1, 0x10000, 399, 2, 0x11000, BIG, 1, 0x12000, ~0u, ~0u, ~0u}, 0) == 0x30 && b.At(0x3080) == 2048 && b.main[0x10000] == big[0] && b.main[0x12000] == 0xEE && b.main[0x12001] == 0xEE,
          "drive: a list ends at the first failure");
    Check(list({BIG + 2, 1, 0xA001, ~0u, ~0u, ~0u}, 0) == 0 && b.main[0xA001] != big[4096 + 1], "drive: a list for the other side");
    b.Send({64, 0, 0x8000000C, 0, 0x1234, 0x5678, 9, 0xC2, 0xA000, 0x20000, 2048}), b.Answer();
    Check(!std::memcmp(&b.main[0x20000], &big[4096], 2048), "drive: and it is there, from the even place on");
    Check(list({BIG + 1, 1, 0x10000, ~0u, ~0u, ~0u}, 2) == 0 && b.At(0x3080) == 2340 && !std::memcmp(&b.main[0x10000 + 12], &big[2048], 2048), "drive: a list of sectors with their heads");
    const auto stream = [&](uint32_t order, uint32_t sector = 0, uint32_t count = 0) { return b.Call(n, 9, Sent({sector, count, 0x10000, order, 0})); };
    Check(stream(2, 0, 4) == 0 && stream(5, 64, 4) == 1 && stream(1, BIG) == 1 && stream(6) == 64 && stream(2, 0, 4) == 4 && stream(2, 0, 4) == 4 && !std::memcmp(&b.main[0x10000], &big[4 * 2048], 4 * 2048), "drive: a stream");
    Check(stream(4, 398) == 1 && stream(2, 0, 4) == 0x300000 && stream(3) == 1 && stream(2, 0, 4) == 0, "drive: a stream's end");
    Check(stream(4, BIG) == 1 && stream(2, 0, 1) == 0 && stream(1, BIG) == 1 && stream(2, 0, 0x8000) == 0, "drive: going somewhere begins no stream, and too much at once is refused");
    Check(b.Call(n, 9, Sent({BIG, 4, 0x10000, 1, 2 << 16})) == 1 && stream(7) == 1 && stream(2, 0, 2) == 2 && !std::memcmp(&b.main[0x10000 + 12], big.data(), 2048) &&
              !std::memcmp(&b.main[0x10000 + 2340 + 12], &big[2048], 2048) && stream(3) == 1 && stream(1, BIG) == 1 && stream(2, 0, 1) == 1 && !std::memcmp(&b.main[0x10000], big.data(), 2048),
          "drive: a stream of sectors with their heads, until the next one begins");
    stream(3);
    for (const uint32_t head : {32u, 36u})
    {
        const uint32_t se = b.Bind(0x80000597);
        Bytes ask(head == 32 ? 0x124 : 0x12C);
        std::memcpy(&ask[head], "\\DATA\\BIG.BIN;1", 16);
        const uint32_t to = 0x7000;
        std::memcpy(&ask[head + 256], &to, 4), std::memset(&b.main[0x7000], 0xEE, 64);
        Check(b.Call(se, 0, ask) == 1 && b.At(0x7000) == BIG && b.At(0x7004) == big.size() && !std::strcmp((const char*)&b.main[0x7008], "BIG.BIN;1") && b.main[0x7000 + head] == 0xEE, "drive: a file's place, form " + std::to_string(head));
        std::memcpy(&ask[head], "cdrom0:\\DATA;1", 15);
        Check(b.Call(se, 0, ask) == 1 && !std::strcmp((const char*)&b.main[0x7008], "DATA") && b.main[0x7000 + 24] == 2, "drive: a folder's place, with the device before its name");
        ask[head + 8] = 'X';
        Check(b.Call(se, 0, ask) == 0, "drive: a file that isn't there");
    }
    Check(b.Call(s, 3, {}) == 0x12 && b.Call(s, 0x0C, {}) == 0x0A && (b.Call(n, 7, {}, 0), b.Call(s, 0x0C, {}) == 0) && (b.Call(n, 6, {}, 0), b.Call(s, 0x0C, {}) == 0x0A) && b.Call(s, 5, Sent({2})) == 1 && b.Word(1) == 0 && b.Call(s, 0x16, {}) == 1 && b.Call(s, 0x22, {}) == 1, "drive: kind of disc, and what it does");
    b.io.clock = [] { return std::array<uint8_t, 6>{26, 12, 31, 23, 59, 8}; };
    Check(b.Call(s, 1, {}) == 1 && !std::memcmp(&b.main[0x80004], "\x00\x08\x59\x23\x00\x31\x12\x26", 8), "drive: the clock");
    b.Call(n, 4, Sent({0}));
    Check(b.io.missing.back() == "function 0x00000004 of service 0x80000595", "drive: what it can't do is written down");
    disc->medium_ = DiscMedium::Dvd;
    Check(b.Call(s, 3, {}) == 0x14, "drive: a DVD");
    disc->medium_ = DiscMedium::Data, disc->length = 500000;
    Check(b.Call(s, 3, {}) == 0x14, "drive: too long for a CD");
    b.io.disc = std::make_shared<ps2_disc::Disc>(iso, 20);
    Check(b.Call(s, 3, {}) == 0x13 && read(2, 401, 2, 0) == 0 && b.main[0x10000] == (uint8_t)(401 * 3) && b.main[0x10000 + 2352] == (uint8_t)(402 * 3), "drive: music");
    read(1, 0xFFFFFF, 1, 0);
    b.Send({64, 0, 0x80000003, 0, 13, 0, 0x4F493A30, 0x50525F, 0});
    Check(b.io.foreign.empty() && b.Bind(NCMD) != 0 && b.Call(b.Bind(SCMD), 4, {}) == 0, "drive: there after a restart with a set of modules");
    b.io.disc = nullptr;
    Check(b.Call(b.Bind(SCMD), 3, {}) == 0 && b.Call(b.Bind(0x8000059A), 0, Sent({1})) == 6 && b.Call(b.Bind(NCMD), 0x0E, {}) == 6 && (b.Call(b.Bind(NCMD), 1, Sent({0, 1, 0x10000, 0, 0, 0}), 0), b.Call(b.Bind(SCMD), 4, {}) == 0x12), "drive: without a disc");
}

void TestPads()
{
    Bench b;
    const uint32_t l = b.Bind(LOADER);
    b.Call(l, 0, Sent({0, 0}, "rom0:PADMAN", 512)), b.Call(l, 0, Sent({0, 0}, "rom0:XPADMAN", 512));
    b.player.there = true, b.player.buttons = iop::B_CROSS | iop::B_LEFT, b.player.sticks[0] = 10, b.player.sticks[3] = 250, b.player.pressure[6] = 40;
    constexpr uint32_t AREA = 0x10000, LINES = 0x11000;
    // The newer service: two halves of 128 bytes, the larger number is the newer one.
    uint32_t s = b.Bind(PAD);
    const auto order = [&](Words w) { b.Call(s, 1, Sent(w, "", 128)); };
    const auto half = [&](uint32_t frame_at, uint32_t step) { return b.At(AREA + frame_at) > b.At(AREA + step + frame_at) ? AREA : AREA + step; };
    order({0x10, 0, 0, 0, LINES});
    Check(b.Word(3) == 1, "begun");
    order({0x12});
    Check(b.Word(3) == 0x400, "its version");
    order({0x0C});
    Check(b.Word(3) == 2, "two ports");
    order({1, 0, 0, 0, AREA});
    Check(b.Word(3) == 1 && b.At(AREA + 88) == 0, "opened, nothing written yet");
    order({1, 0, 1, 0, 0x20000});
    Check(b.Word(3) == 0, "no second slot");
    order({1, 2, 0, 0, 0x20000});
    Check(b.Word(3) == 0, "no third port");
    b.io.HalfPicture();
    uint32_t at = half(88, 128);
    Check(b.At(at + 88) == 1 && b.main[at + 112] == 6 && b.main[at + 113] == 0 && b.At(at + 96) == 32 && b.main[at + 1] == 0x41 && b.main[at + 2] == 0x7F && b.main[at + 3] == 0xBF && b.main[at + 4] == 0x80, "without sticks at first");
    Check(b.At(LINES + 128) == 1 && b.At(LINES + 132) == 1 && b.At(LINES + 136) == 0, "which ports are open");
    order({6, 0, 0, 1, 3});
    Check(b.Word(5) == 1, "with sticks, please");
    b.io.HalfPicture();
    Check(half(88, 128) != at, "the other half");
    at = half(88, 128);
    Check(b.At(at + 88) == 2 && b.main[at + 1] == 0x73 && b.main[at + 4] == 10 && b.main[at + 7] == 250 && b.main[at + 8 + 6] == 0 && b.main[at + 100] == 2 && b.main[at + 101] == 0x73 && b.main[at + 104] == 2 && b.main[at + 105] == 1 &&
              b.main[at + 80] == 4 && b.main[at + 82] == 7 && b.main[at + 106] == 2 && b.main[at + 51] == 0x0A && b.main[at + 110] == 1 && b.main[at + 114] == 1, "sticks, kinds and motors");
    order({9, 0, 0});
    Check(b.Word(3) == 0x3FFFF, "what it can report");
    order({0x0A, 0, 0, 0xFFF});
    Check(b.Word(4) == 1, "how hard, please");
    b.io.HalfPicture(), at = half(88, 128);
    Check(b.main[at + 1] == 0x79 && b.main[at + 8 + 6] == 40 && b.main[at + 8 + 1] == 0xFF && b.main[at + 8] == 0, "how hard they are pressed");
    order({6, 0, 0, 0, 3}), order({6, 0, 0, 1, 3}); // (digital mode has no pressure: it is forgotten there)
    b.io.HalfPicture(), at = half(88, 128);
    Check(b.main[at + 1] == 0x73, "pressure is gone after digital mode");
    order({0x0A, 0, 0, 0xFFF});
    order({0x0A, 0, 0, 0});
    b.io.HalfPicture(), at = half(88, 128);
    Check(b.main[at + 1] == 0x73, "and no longer");
    order({8, 0, 0, 0xFFFF0100, 0xFFFF});
    order({7, 0, 0, 0x00008001, 0});
    Check(b.Word(5) == 1 && b.motors == std::vector<std::string>{"0+128"}, "the motors");
    order({8, 0, 0, 0xFFFF0001, 0xFFFF});
    order({7, 0, 0, 0x00000040, 0});
    Check(b.motors.back() == "0-64", "the motors the other way round");
    b.player.there = false;
    b.io.HalfPicture(), at = half(88, 128);
    Check(b.main[at + 112] == 0 && b.At(at + 96) == 0 && b.main[at + 114] == 0, "pulled out");
    b.player.there = true;
    order({0x0E, 0, 0, 0, 1});
    const uint32_t frame = b.At(at + 88);
    b.io.HalfPicture();
    Check(b.Word(3) == 1 && b.At(half(88, 128) + 88) == frame, "closed: nothing is written any more");
    // The older one: 64 or 128 bytes a half, told by the ones the program puts there first.
    s = b.Bind(OLD_PAD);
    for (const uint32_t step : {64u, 128u})
    {
        std::fill_n(b.main.begin() + AREA, 256, (uint8_t)0);
        std::fill_n(b.main.begin() + AREA + 8, 32, (uint8_t)0xFF), std::fill_n(b.main.begin() + AREA + step + 8, 32, (uint8_t)0xFF);
        order({0x80000100, 0, 0, 0, AREA});
        Check(b.Word(3) == 1, "opened the old way");
        b.io.HalfPicture(), b.io.HalfPicture(), at = half(0, step);
        Check(b.At(at) == 2 && b.main[at + 4] == 6 && b.main[at + 5] == 0 && b.At(at + 40) == 32 && b.main[at + 8 + 1] == 0x41 && b.main[at + 8 + 3] == 0xBF && b.main[AREA + 2 * step + 8] == 0, "a half of " + std::to_string(step) + " bytes");
        Check(std::all_of(b.main.begin() + AREA + 2 * step, b.main.begin() + AREA + 2 * step + 128, [](uint8_t v) { return v == 0; }), "nothing written behind the two halves of " + std::to_string(step));
    }
    const auto told = [&](Words w) { return order(w), b.Word(5); };
    Check(told({0x80000104, 0, 0, 4, ~0u}) == 2 && told({0x80000104, 0, 0, 4, 1}) == 7 && told({0x80000104, 0, 0, 1, 0}) == 4 && told({0x80000105, 0, 0, 1, 3}) == 1 && told({0x80000104, 0, 0, 1, 0}) == 7 && told({0x80000104, 0, 0, 3, 0}) == 1, "kinds of reports, the old way");
    Check(told({0x80000102, 0, 0, ~0u, 0}) == 2 && told({0x80000102, 0, 0, 1, 4}) == 0x14 && told({0x80000102, 0, 0, 5, 1}) == 0 && told({0x80000102, 0, 0, 0, 0}) == 0, "motors, the old way");
    order({0x80000199});
    Check(b.io.missing.back() == "pads, order 0x80000199", "an unknown order");
    // A buffer that isn't in memory: nothing is written, nothing breaks.
    order({0x80000100, 0, 0, 0, 0xFFFFF0});
    b.io.HalfPicture(), b.io.HalfPicture();
}

void TestCardCalls(const fs::path& at)
{
    for (const bool newer : {false, true})
    {
        const std::string kind = newer ? " (newer)" : " (older)";
        Bench b;
        std::string why;
        const fs::path file = at / (newer ? "newer.ps2" : "older.ps2");
        b.io.card[0].Insert(file, why);
        const uint32_t l = b.Bind(LOADER);
        b.Call(l, 0, Sent({0, 0}, newer ? "rom0:XMCSERV" : "rom0:MCSERV", 512));
        const uint32_t s = b.Bind(CARD);
        // As PS2SDK does it: a call that is refused, then the newer beginning. If the answer doesn't change, the module is the older one.
        const auto f = [&](uint32_t n, uint32_t o) { return newer ? n : o; };
        b.Call(s, 0x0A, Sent({~0u}, "", 48), 4), b.Call(s, 0x7A, Sent({~0u}, "", 48), 4);
        Check(b.Word(0) == Minus(5) && b.Call(s, f(0x70, 0xFE), Sent({}, "", 48), 12) == Minus(5) && b.Call(s, f(0xFE, 0x70), Sent({}, "", 48), 12) == 0 && (!newer || (b.Word(1) >= 0x205 && b.Word(2) >= 0x206)), "which module it is" + kind);
        const auto with = [&](uint32_t function, Words w) { return (int32_t)b.Call(s, function, Sent(w, "", 48), 4); };
        const auto name = [&](uint32_t function, uint32_t port, uint32_t flags, uint32_t most, uint32_t table, const std::string& text) { return (int32_t)b.Call(s, function, Sent({port, 0, flags, most, table}, text, 1044), 4); };
        const auto info = [&](uint32_t port) { return b.Put(0x5000, 99), b.Put(0x5004, 99), b.Put(0x5090, 99), with(f(1, 0x78), {0, port, 0, 1, 1, 1, 0, 0x5000}); };
        Check(info(0) == -1 && b.At(0x5000) == 2 && b.At(0x5004) == 7999 && b.At(0x5090) == (newer ? 1u : 99u) && info(0) == 0, "a card, and still the same one" + kind);
        Check(info(1) == -12 && b.At(0x5000) == 0 && info(7) == -1 && name(f(2, 0x71), 1, 0x203, 0, 0, "/x") == -12, "no card" + kind);
        Check(name(f(2, 0x71), 0, 0x40, 0, 0, "/GAME") == 0 && name(f(2, 0x71), 0, 0x40, 0, 0, "/GAME") == -4 && name(f(2, 0x71), 0, 1, 0, 0, "/GAME/a") == -4, "folders" + kind);
        const int32_t a = name(f(2, 0x71), 0, 0x203, 0, 0, "/GAME/a");
        // write: the first bytes come along, the rest lies in the program's memory
        for (uint32_t n = 0; n < 1000; n++)
            b.main[0x7000 + n] = (uint8_t)(n * 3);
        Bytes w = Sent({(uint32_t)a, 0, 0, 995, 0, 5, 0x7005, 0}, "", 48);
        std::copy_n(b.main.begin() + 0x7000, 5, w.begin() + 32);
        Check(a == 0 && b.Call(s, f(6, 0x74), w, 4) == 1000 && with(f(4, 0x75), {(uint32_t)a, 0, 0, 0, 100, 0}) == 100, "written" + kind);
        b.Put(0x5000, 9), b.Put(0x5004, 9);
        Check(with(f(5, 0x73), {(uint32_t)a, 0, 0, 2000, 0, 0, 0x8001, 0x5000}) == 900 && !std::memcmp(&b.main[0x8001], &b.main[0x7000 + 100], 900) && !b.At(0x5000) && !b.At(0x5004), "read" + kind);
        Check(with(f(5, 0x73), {(uint32_t)a, 0, 0, 0xFFFFFFFF, 0, 0, 0x8001, 0}) == 0 && with(f(6, 0x74), {(uint32_t)a, 0, 0, 0xFFFFFFFF, 0, 0, 0x7000, 0}) == -5 && with(f(6, 0x74), {(uint32_t)a, 0, 0, 100, 0, 0, 0xFFFF0000, 0}) == -5, "sizes and places from nowhere" + kind);
        Check(with(f(0x0A, 0x7A), {(uint32_t)a}) == 0 && fs::exists(file) && with(f(3, 0x72), {(uint32_t)a}) == 0 && with(f(3, 0x72), {(uint32_t)a}) == -5 && with(f(3, 0x72), {77}) == -5, "closed" + kind);
        {   // review of #159: a card in port 1: its files are numbered 5 to 9, and the calls by number reach that card
            b.io.card[1].Insert(at / (newer ? "newer1.ps2" : "older1.ps2"), why);
            const int32_t p = name(f(2, 0x71), 1, 0x203, 0, 0, "/p1");
            Bytes w1 = Sent({(uint32_t)p, 0, 0, 0, 0, 4, 0x7000, 0}, "", 48);
            std::memcpy(&w1[32], "port", 4);
            const bool written = b.Call(s, f(6, 0x74), w1, 4) == 4 && with(f(3, 0x72), {(uint32_t)p}) == 0;
            const int32_t q = name(f(2, 0x71), 1, 1, 0, 0, "/p1");
            const bool read = with(f(5, 0x73), {(uint32_t)q, 0, 0, 4, 0, 0, 0x8100, 0}) == 4 && !std::memcmp(&b.main[0x8100], "port", 4) && with(f(3, 0x72), {(uint32_t)q}) == 0;
            ps2::MemoryCard::Entry e;
            Check(p == 5 && q == 5 && written && read && b.io.card[1].Info("/p1", e) == 0 && e.length == 4 && b.io.card[0].Info("/p1", e) == ps2::MemoryCard::NO_ENTRY,
                  "a file on the card in port 1, by its number: " + std::to_string(p) + kind);
        }
        Check(name(f(0x0D, 0x76), 0, 0, 2, 0x9000, "/GAME/*") == 2 && name(f(0x0D, 0x76), 0, 1, 9, 0x9000, "/GAME/*") == 1 && !std::strcmp((const char*)&b.main[0x9020], "a") && b.At(0x9010) == 1000 && (b.At(0x9014) & 0xFFFF) == 0x8497, "a list" + kind);
        Check(name(f(0x0C, 0x7B), 0, 0, 0, 0xA000, "GAME") == 0 && !std::strcmp((const char*)&b.main[0xA000], "/") && name(f(0x0C, 0x7B), 0, 0, 0, 0xA000, "..") == 0 && !std::strcmp((const char*)&b.main[0xA000], "/GAME"), "the current folder" + kind);
        std::fill_n(b.main.begin() + 0x9000, 64, (uint8_t)0);
        b.Put(0x9014, 0x2007), std::memcpy(&b.main[0x9020], "b", 2);
        Check(name(f(0x0E, 0x7C), 0, 4, 0, 0x9000, "/GAME/a") == 0 && name(f(0x0E, 0x7C), 0, 0x10, 0, 0x9000, "/GAME/a") == 0 && name(f(0x0F, 0x79), 0, 0, 0, 0, "/GAME/a") == -4, "changed and renamed" + kind);
        name(f(0x0D, 0x76), 0, 0, 9, 0x9000, "/GAME/b");
        Check((b.At(0x9014) & 0xFFFF) == 0xA017, "its new bits" + kind);
        if (newer)
            Check(name(0x12, 0, 0, 0, 0, "/GAME") == 1 && with(0x14, {1}) == 0, "room in a folder");
        Check(name(f(0x0F, 0x79), 0, 0, 0, 0, "/GAME") == -6 && name(f(0x0F, 0x79), 0, 0, 0, 0, "/GAME/b") == 0 && name(f(0x0F, 0x79), 0, 0, 0, 0, "/GAME") == 0, "deleted" + kind);
        Check(with(f(0x11, 0x80), {0, 0}) == 0 && info(0) == -2 && with(f(0x10, 0x77), {0, 0}) == 0 && info(0) == -1 && info(0) == 0, "unformatted, formatted: another card" + kind);
        Check(with(0x33, {0}) == 0 && b.io.missing.back() == "memory cards, function 0x00000033", "pages: not yet" + kind);
    }
}
// Review of #159: a restart closes (and so writes) the card's open files; a full card says so with -28 through the file calls.
void TestCardEnds(const fs::path& at)
{
    using Card = ps2::MemoryCard;
    std::string why;
    {
        Bench b;
        const fs::path file = at / "restart.ps2";
        b.io.card[0].Insert(file, why);
        const uint32_t f = b.Bind(FILES);
        const int32_t c = (int32_t)b.Call(f, 0, Sent({0x203}, "mc0:r", 260));
        const bool written = b.Call(f, 3, Sent({(uint32_t)c, 0x2000, 5, 5}, "abcde", 32)) == 5 && !fs::exists(file);
        b.Send({64, 0, 0x80000003, 0, 0, 0});
        Card again;
        Card::Entry e;
        Check(c >= 3 && written && again.Insert(file, why) && again.Info("/r", e) == 0 && e.length == 5, "a restart closes the card's open file: it is on the disk");
    }
    {
        Bench b;
        Card& card = b.io.card[0];
        card.Insert(at / "full.ps2", why);
        card.Close(card.Open("/x", Card::READ | Card::WRITE | Card::CREATE));
        const int32_t big = card.Open("/big", Card::READ | Card::WRITE | Card::CREATE);
        const std::vector<uint8_t> all((size_t)card.Free() * 1024);
        const bool full = card.Write(big, all.data(), (uint32_t)all.size()) == (int32_t)all.size() && card.Close(big) == 0 && card.Free() == 0;
        const uint32_t f = b.Bind(FILES);
        const int32_t x = (int32_t)b.Call(f, 0, Sent({2}, "mc0:x", 260));
        Check(full && x >= 3 && b.Call(f, 3, Sent({(uint32_t)x, 0x2000, 1, 1}, "z", 32)) == Minus(28) && b.Call(f, 1, Sent({(uint32_t)x})) == 0, "a full card: -28 through the file calls");
    }
}

// --- sound: PS2SDK's audsrv answered (runtime/ps2/sound.h) ---
// A module file for the I/O processor as small as it gets: its own header with a name, and code that holds one list of wanted functions.
// in_code: the name lies in the code, as PS2SDK puts it (the header's first word points at a pair: name's address, version).
Bytes Module(const std::string& name, const std::string& wants, bool in_code = false)
{
    Words code = {0x03E00008, 0}; // (a function that returns)
    if (in_code)
    {
        code.insert(code.end(), {16, 0x0104}); // at 8: the pair; at 16: the name
        Words text((name.size() + 4) / 4);
        std::memcpy(text.data(), name.c_str(), name.size());
        code.insert(code.end(), text.begin(), text.end());
    }
    if (!wants.empty())
    {
        char lib[8]{};
        std::memcpy(lib, wants.data(), std::min<size_t>(8, wants.size()));
        Words w(2);
        std::memcpy(w.data(), lib, 8);
        code.insert(code.end(), {0x41E00000, 0, 0x0101, w[0], w[1], 0x03E00008, 0x24000004, 0x03E00008, 0x24000005, 0, 0});
    }
    Bytes mod(26 + (in_code ? 1 : name.size() + 1));
    const uint32_t info[6] = {in_code ? 8u : 0u, 0, 0, (uint32_t)code.size() * 4, 0, 0};
    std::memcpy(mod.data(), info, 24), mod[24] = 1, mod[25] = 1;
    if (!in_code)
        std::memcpy(&mod[26], name.c_str(), name.size() + 1);
    Bytes f(52 + 64);
    auto put = [&](size_t at, uint32_t v, int n) { for (int k = 0; k < n; k++) f[at + k] = (uint8_t)(v >> (8 * k)); };
    const uint8_t magic[7] = {0x7F, 'E', 'L', 'F', 1, 1, 1};
    std::memcpy(f.data(), magic, 7);
    put(16, 0xFF80, 2), put(18, 8, 2), put(28, 52, 4), put(42, 32, 2), put(44, 2, 2), put(46, 40, 2);
    const uint32_t mod_at = (uint32_t)f.size(), code_at = mod_at + (uint32_t)mod.size();
    put(52, 0x70000080, 4), put(56, mod_at, 4), put(68, (uint32_t)mod.size(), 4), put(72, (uint32_t)mod.size(), 4);
    put(84, 1, 4), put(88, code_at, 4), put(92, 0, 4), put(100, (uint32_t)code.size() * 4, 4), put(104, (uint32_t)code.size() * 4, 4);
    f.insert(f.end(), mod.begin(), mod.end());
    const size_t c = f.size();
    f.resize(c + code.size() * 4), std::memcpy(&f[c], code.data(), code.size() * 4);
    return f;
}
void TestSound(const fs::path& at)
{
    constexpr uint32_t AUDSRV = 0x870884e;
    // Blocks due after so many half pictures: 512 samples at 48 kHz = 3,145,728 of the main processor's cycles.
    const auto due = [](int fields) { return (size_t)(fields * (294912000ll * 1001 / 60000) / 3145728); };
    {
        const Bytes m = Module("audsrv", "libsd", true); // as PS2SDK builds it
        std::ofstream(at / "audsrv.irx", std::ios::binary).write((const char*)m.data(), (std::streamsize)m.size());
        const Bytes plain = Module("audsrv", "libsd");      // its name in the header
        std::ofstream(at / "audsrv2.irx", std::ios::binary).write((const char*)plain.data(), (std::streamsize)plain.size());
        const Bytes other = Module("othersnd", "libsd");
        std::ofstream(at / "other.irx", std::ios::binary).write((const char*)other.data(), (std::streamsize)other.size());
    }
    Bench b;
    b.io.folder = at;
    std::vector<int16_t> out;
    b.io.sound = [&](const int16_t* p, int n) { out.insert(out.end(), p, p + n * 2); };
    const uint32_t l = b.Bind(LOADER);
    const auto load = [&](const char* name) { return (int32_t)b.Call(l, 0, Sent({0, 0}, name, 512)); };
    const int32_t without = load("host:audsrv.irx");
    Check(without == -200 && !b.Bind(AUDSRV) && std::count(b.io.missing.begin(), b.io.missing.end(), "a module that wants LIBSD, which isn't loaded: audsrv") == 1,
          "audsrv can't start without LIBSD: " + std::to_string(without) + " " + (b.io.missing.empty() ? "" : b.io.missing.front()));
    Check(load("rom0:LIBSD") > 0 && load("host:audsrv.irx") > 0 && load("host:audsrv2.irx") > 0 && load("host:other.irx") == -200,
          "with LIBSD it starts (its name in the code or in the header); another sound module would have to run");
    {   // PS2SDK's file driver for discs, from the disc: the device "cdfs" is there once it is loaded, and gone with a restart
        Bench d;
        d.io.disc = std::make_shared<ps2_disc::Disc>(ps2_disc::Iso({{"CDFS.IRX;1", Module("cdfs_driver", "")}, {"OTHER.IRX;1", Module("othersnd", "nowhere")}, {"A/B.TXT;1", ps2_disc::Text("over cdfs")}}));
        const auto open = [&] { return (int32_t)d.Call(d.Bind(FILES), 0, Sent({1}, "cdfs:/A/B.TXT", 260)); };
        const auto from_disc = [&](const char* name) { return (int32_t)d.Call(d.Bind(LOADER), 0, Sent({0, 0}, name, 512)); };
        const int32_t before = open(), driver = from_disc("cdrom0:\\CDFS.IRX;1"), f = open();
        Check(before == -19 && driver > 0 && f >= 3 && d.Call(d.Bind(FILES), 2, Sent({(uint32_t)f, 0x1000, 99, 0})) == 9 && !std::memcmp(&d.main[0x1000], "over cdfs", 9) && d.io.foreign.empty(), "cdfs: " + std::to_string(driver));
        Check(from_disc("cdrom0:\\OTHER.IRX;1") == -200 && d.io.foreign == "othersnd", "a module that can't run is remembered: " + d.io.foreign);
        d.Send({64, 0, 0x80000003, 0, 0, 0});
        Check(open() == -19, "cdfs: gone with a restart");
    }
    const uint32_t s = b.Bind(AUDSRV);
    Check(s != 0, "audsrv's service is there");
    const iop::Audsrv& a = b.io.audsrv();
    // Before INIT: nothing goes out yet, and a stream is refused.
    b.io.HalfPicture();
    Check(b.Call(s, 4, Sent({4, 0x01000100})) == Minus(1) && out.size() == 1024 && std::all_of(out.begin(), out.end(), [](int16_t v) { return v == 0; }), "silence before INIT; PLAY_AUDIO refused");
    Check(b.Call(s, 0, Sent({}, "", 64)) == 0 && a.ring_size == 20480 && b.Call(s, 0x1a, Sent({0})) == 10240 && b.Call(s, 0x1b, Sent({0})) == 10240,
          "INIT: 48 kHz, a ring of ten blocks, half of it ahead");
    Check(b.Call(s, 2, Sent({22050, 16, 2})) == 1 && b.Call(s, 2, Sent({22050, 16, 3})) == 0 && b.Call(s, 2, Sent({32000, 8, 1})) == 1 && b.Call(s, 2, Sent({8000, 16, 2})) == 0,
          "formats it takes");
    Check(b.Call(s, 3, Sent({8000, 16, 2})) == Minus(3) && a.ring_size == 20480, "a format it doesn't take changes nothing");
    Check(b.Call(s, 3, Sent({22050, 16, 2})) == 0 && a.ring_size == 9400 && b.Call(s, 0x1a, Sent({0})) == 4700 && b.Call(s, 0x1b, Sent({0})) == 4700, "22,050 Hz stereo: 940 bytes a block");
    Check(b.Call(s, 7, Sent({0x4000})) == 5 && b.Call(s, 7, Sent({Minus(1)})) == 5 && b.Call(s, 7, Sent({0x3fff})) == 0, "volumes from 0 to 0x3fff");
    Check(b.Call(s, 8, Sent({4701})) == 5 && b.Call(s, 8, Sent({4700})) == 0 && b.Call(s, 8, Sent({0})) == 0, "a callback for at most half the ring");
    Check(b.Call(s, 5, Sent({9401})) == 5 && b.Call(s, 5, Sent({4700})) == 0, "WAIT_AUDIO: too much for the ring, or room enough at once");
    // A stream of constant samples: left 1000, right -2000. It takes only what fits.
    Words pairs(1500, 0xF830'03E8u);
    Check(b.Call(s, 4, Sent({6000}, std::string((const char*)pairs.data(), 6000), 0)) == 4700 && b.Call(s, 0x1a, Sent({0})) == 0, "PLAY_AUDIO takes what fits");
    Check(b.Call(s, 0x1b, Sent({0})) == 0, "QUEUED at a full ring is 0, as the module answers (write and read at the same place)");
    // WAIT_AUDIO now waits: no answer until a block has made room; a second call to audsrv waits behind it, the file service doesn't.
    const auto ask = [&](uint32_t server, uint32_t function, uint32_t word, uint32_t back) {
        b.io.Receive(b.buffer, &word, 4, false);
        b.Send({64, 0, 0x8000000A, 0, 0x1234, 0x7F000, 9, 0xC1, function, 4, back, 4, 1, server});
    };
    out.clear();
    ask(s, 5, 940, 0x81000), ask(s, 0x1a, 0, 0x81004);
    const uint32_t files = b.Bind(FILES);
    Check(b.io.Waits() && b.io.to_main.empty() && b.Call(files, 1, Sent({99})) == Minus(9), "WAIT_AUDIO waits, and holds up only audsrv");
    b.Put(0x81000, 77), b.Put(0x81004, 77);
    b.io.HalfPicture(); // the second half picture: blocks 2 and 3 since the start (a half picture is 1.56 blocks)
    const Words first = b.Answer(), second = b.Answer();
    Check(out.size() == 1024 * (due(2) - due(1)) && first[2] == 0x80000008 && second[2] == 0x80000008 && b.At(0x81000) == 0 && b.At(0x81004) == 940 && !b.io.Waits(),
          "right after the first block: room for 940 bytes, both calls answered in order");
    // The first five blocks play what lay in the ring's second half (zeros), then the stream; input volume 0x3fff (about half: 0x7FFF is full, as in PCSX2),
    // core volume 0x3fff (full): 1000 -> 499 -> 498, -2000 -> -1000.
    for (int n = 0; n < 6; n++)
        b.io.HalfPicture();
    const size_t first_loud = (size_t)(std::find_if(out.begin(), out.end(), [](int16_t v) { return v != 0; }) - out.begin());
    Check(first_loud == 5 * 1024 && out[first_loud] == 498 && out[first_loud + 1] == -1000 && out[first_loud + 1022] == 498 && out[first_loud + 1023] == -1000,
          "the stream begins half a ring later: " + std::to_string(first_loud));
    Check(out.size() == 1024 * (due(8) - due(1)), "blocks come at the console's time: " + std::to_string(out.size() / 1024));
    // STOP: silent, and the ring isn't read meanwhile.
    const int queued = a.Queued();
    out.clear();
    Check(b.Call(s, 6, Sent({0})) == 0, "STOP_AUDIO");
    b.io.HalfPicture(), b.io.HalfPicture();
    Check(!out.empty() && std::all_of(out.begin(), out.end(), [](int16_t v) { return v == 0; }) && a.Queued() == queued, "stopped: silence, the ring waits");
    // A fresh side with audsrv started and 22,050 Hz stereo: its sixth block is the first of the stream.
    struct Fresh
    {
        Bench c;
        std::vector<int16_t> o;
        uint32_t s = 0;
        Fresh(const fs::path& folder)
        {
            c.io.folder = folder;
            c.io.sound = [this](const int16_t* p, int n) { o.insert(o.end(), p, p + n * 2); };
            const uint32_t l = c.Bind(LOADER);
            c.Call(l, 0, Sent({0, 0}, "rom0:LIBSD", 512)), c.Call(l, 0, Sent({0, 0}, "host:audsrv.irx", 512));
            s = c.Bind(0x870884e);
            c.Call(s, 0, Sent({}, "", 64)), c.Call(s, 3, Sent({22050, 16, 2}));
        }
    };
    {   // The volume is the input's: half of it, half as loud.
        Fresh f(at);
        Check(f.c.Call(f.s, 7, Sent({0x2000})) == 0 && f.c.Call(f.s, 4, Sent({4700}, std::string((const char*)pairs.data(), 4700), 0)) == 4700, "half the volume");
        for (int n = 0; n < 4; n++)
            f.c.io.HalfPicture();
        Check(f.o.size() >= 6 * 1024 && f.o[5 * 1024] == 249 && f.o[5 * 1024 + 1] == -500, "half as loud");
    }
    {   // A call behind one that still waits waits too, even when it alone could be answered.
        Fresh f(at);
        f.c.Call(f.s, 4, Sent({4700}, std::string((const char*)pairs.data(), 4700), 0));
        for (const auto& [function, word] : {std::pair<uint32_t, uint32_t>{5, 9000}, {0x1a, 0}})
        {
            f.c.io.Receive(f.c.buffer, &word, 4, false);
            f.c.Send({64, 0, 0x8000000A, 0, 0x1234, 0x7F000, 9, 0xC1, function, 4, 0x81000, 4, 1, f.s});
        }
        f.c.io.HalfPicture();
        Check(f.c.io.Waits() && f.c.io.to_main.empty(), "AVAILABLE behind a WAIT_AUDIO that still waits isn't answered first");
    }
    {   // 8 bits, mono: unsigned, 128 is silence. 22,050 Hz mono 8 bits has a ring of 2,350 bytes that starts at 1,172: the sixth block reaches past
        // the ring's end (into what lies behind it) and the stream begins with the seventh. (Zeros in the ring are the lowest 8-bit value, not silence.)
        Fresh f(at);
        Check(f.c.Call(f.s, 3, Sent({22050, 8, 1})) == 0 && f.c.Call(f.s, 0x1a, Sent({0})) == 1172 &&
                  f.c.Call(f.s, 4, Sent({1172}, std::string(1172, (char)168), 0)) == 1172, "22,050 Hz mono 8 bits");
        for (int n = 0; n < 5; n++)
            f.c.io.HalfPicture();
        const int32_t v = ((40 * 256 * 16383 >> 15) * 32766) >> 15; // (input volume 0x3fff of 0x7FFF, then the core's full one)
        Check(f.o.size() >= 7 * 1024 && f.o[5 * 1024 + 1022] != v && f.o[6 * 1024] == v && f.o[6 * 1024 + 1] == v && f.o[6 * 1024 + 1023] == v,
              "8 bits: 168 is 40 above silence, on both sides, from the seventh block");
    }
    {   // A ramp: each of the 512 output samples takes the input sample at or before its time (235 of them a block).
        Fresh f(at);
        std::vector<int16_t> ramp(2350);
        for (size_t n = 0; n < ramp.size(); n++)
            ramp[n] = (int16_t)((n & 1 ? -1 : 1) * (int)(n / 2) * 10);
        f.c.Call(f.s, 4, Sent({4700}, std::string((const char*)ramp.data(), 4700), 0));
        for (int n = 0; n < 4; n++)
            f.c.io.HalfPicture();
        const auto heard = [](int32_t v) { return ((v * 16383 >> 15) * 32766) >> 15; };
        bool ok = f.o.size() >= 6 * 1024;
        for (int p = 0; ok && p < 512; p++)
        {
            const int32_t v = (p * 235 / 512) * 10;
            ok = f.o[5 * 1024 + p * 2] == heard(v) && f.o[5 * 1024 + p * 2 + 1] == heard(-v);
        }
        Check(ok, "22,050 Hz to 48 kHz: the sample at or before each one's time, left and right apart");
    }
    // QUIT: the blocks stop; INIT again changes nothing (as the module does), a restart of the I/O side forgets audsrv.
    Check(b.Call(s, 1, Sent({0})) == 0 && b.Call(s, 0, Sent({}, "", 64)) == 0 && !a.sending, "QUIT, and INIT again doesn't restart it");
    ask(s, 5, 9400, 0x81000);
    Check(b.io.Waits(), "a call waits");
    for (int n = 0; n < 200; n++)
        ask(s, 0x1a, 0, 0x81004);
    const bool kept = !b.io.flooded;
    for (int n = 0; n < 200; n++)
        ask(s, 0x1a, 0, 0x81004);
    Check(kept && b.io.flooded, "calls behind it are kept, but not without end");
    b.Send({64, 0, 0x80000003, 0, 0, 0});
    Check(!b.io.Waits() && b.Bind(AUDSRV) == 0 && !a.initialized, "a restart forgets audsrv and the call that waited");
    Check(!b.io.flooded, "and the flood is over");
    b.io.to_main.clear();
    // The same module again and again, from the ROM and from the program
    const uint32_t again = b.Bind(LOADER);
    int32_t last = 0;
    int many = 0;
    for (; many < 2000 && (last = (int32_t)b.Call(again, 0, Sent({0, 0}, many % 2 ? "host:audsrv.irx" : "rom0:LIBSD", 512))) > 0; many++)
        ;
    Check(many == 500 && last == -400 && b.Bind(AUDSRV) != 0, "modules without end: " + std::to_string(many) + " " + std::to_string(last));
}
} // namespace

void TestIoSide()
{
#if defined(_WIN32)
    const int id = _getpid();
#else
    const int id = (int)getpid();
#endif
    const fs::path at = fs::temp_directory_path() / ("recomparch_ps2_io_" + std::to_string(id));
    std::error_code ec;
    fs::remove_all(at, ec), fs::create_directories(at);
    std::ofstream(at / "text.txt") << "no module";
    TestWire();
    TestModules(at);
    TestFiles(at);
    TestDisc(at);
    TestPads();
    TestCardCalls(at);
    TestCardEnds(at);
    TestSound(at);
    fs::remove_all(at, ec);
}
