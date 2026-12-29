// SPDX-License-Identifier: GPL-3.0-or-later
//
// Memory cards (runtime/ps2/memory_card.h): what is written is read back by a second reader made after mymc's rules (public domain),
// and no save is ever lost, whatever happens to the disk or to the program in the middle of it.
#include "platform/save_file.h"
#include "ps2/memory_card.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#if !defined(_WIN32)
#include <csignal>
#include <sys/resource.h>
#include <unistd.h>
#else
#include <process.h>
#endif

void Check(bool ok, const std::string& what);

namespace
{
namespace fs = std::filesystem;
using Card = ps2::MemoryCard;
using Data = std::vector<uint8_t>;
constexpr uint32_t RW_NEW = Card::READ | Card::WRITE | Card::CREATE;
constexpr size_t RAW = 528;

struct Place // a folder of our own, gone at the end
{
    fs::path at;
    Place()
    {
#if defined(_WIN32)
        const int id = _getpid();
#else
        const int id = (int)getpid();
#endif
        at = fs::temp_directory_path() / ("recomparch_ps2_cards_" + std::to_string(id));
        fs::remove_all(at);
        fs::create_directories(at);
    }
    ~Place()
    {
        std::error_code ec;
        fs::remove_all(at, ec);
    }
};
Data FileOf(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    Data d(fs::exists(p) ? (size_t)fs::file_size(p) : 0);
    f.read((char*)d.data(), (std::streamsize)d.size());
    return d;
}
void PutFile(const fs::path& p, const Data& d) { std::ofstream(p, std::ios::binary).write((const char*)d.data(), (std::streamsize)d.size()); }
Data Some(uint32_t size, uint32_t seed)
{
    Data d(size);
    std::mt19937 r(seed);
    for (uint8_t& b : d)
        b = (uint8_t)r();
    return d;
}
int32_t Save(Card& c, const std::string& path, const Data& d, uint32_t part = 700)
{
    const int32_t f = c.Open(path, RW_NEW | Card::TRUNCATE);
    if (f < 0)
        return f;
    for (size_t at = 0; at < d.size(); at += part)
        if (const int32_t n = c.Write(f, &d[at], (uint32_t)std::min<size_t>(part, d.size() - at)); n < 0)
            return c.Close(f), n;
    return c.Close(f);
}
Data Load(Card& c, const std::string& path)
{
    Data d;
    const int32_t f = c.Open(path, Card::READ);
    if (f < 0)
        return {0xBA, 0xD0};
    uint8_t part[1500];
    for (int32_t n; (n = c.Read(f, part, sizeof part)) > 0;)
        d.insert(d.end(), part, part + n);
    c.Close(f);
    return d;
}

// The second reader: only the file, only the rules. Every path on the card with its content; a folder has the content "folder".
using Tree = std::map<std::string, Data>;
struct Reader
{
    Data image;
    uint32_t first = 0;
    std::string trouble;
    uint32_t taken = 0;
    uint32_t W(size_t cluster, uint32_t at) const
    {
        uint32_t v = 0;
        const size_t p = (cluster * 2 + at / 512) * RAW + at % 512;
        if (p + 4 <= image.size())
            std::memcpy(&v, &image[p], 4);
        return v;
    }
    uint32_t Next(uint32_t n) const { return W(W(W(0, 0x50 + n / 65536 * 4), n / 256 % 256 * 4), n % 256 * 4); }
    Data Content(uint32_t at, uint32_t length)
    {
        Data d;
        if (at == 0xFFFFFFFF && length)
            trouble = "a file with a length and no place";
        while (at != 0xFFFFFFFF && taken < 20000)
        {
            taken++;
            if (!(at >> 31) && !(Next(at) >> 31))
                trouble = "a piece in use that the table calls free";
            for (uint32_t k = 0; k < 1024; k += 4)
            {
                const uint32_t v = W(first + at, k);
                d.insert(d.end(), (const uint8_t*)&v, (const uint8_t*)&v + 4);
            }
            const uint32_t next = Next(at);
            at = next == 0xFFFFFFFF ? next : next & 0x7FFFFFFF;
        }
        if (d.size() < length || (length && d.size() >= length + 1024 && d.size() > 1024))
            trouble = "a chain that doesn't fit its length";
        d.resize(length);
        return d;
    }
    void Folder(const std::string& path, uint32_t at, uint32_t entries, uint32_t parent, uint32_t index, Tree& out)
    {
        const Data d = Content(at, entries * 512);
        const auto U = [&](size_t p) { uint32_t v; std::memcpy(&v, &d[p], 4); return v; };
        if (entries < 2 || std::strcmp((const char*)&d[64], ".") || std::strcmp((const char*)&d[512 + 64], "..") || (!path.empty() && (U(16) != parent || U(20) != index)))
            trouble = "a folder that doesn't begin with itself: " + path;
        for (uint32_t n = 2; n < entries && trouble.empty(); n++)
        {
            const size_t e = n * 512;
            if (!(U(e) & 0x8000))
                continue;
            const std::string name = path + "/" + (const char*)&d[e + 64];
            if (U(e) & 0x20)
                out[name] = {'f'}, Folder(name, U(e + 16), U(e + 4), at, n, out);
            else
                out[name] = Content(U(e + 16), U(e + 4));
        }
    }
    Tree Read()
    {
        Tree out;
        first = W(0, 0x34);
        if (image.size() != 8650752 || std::memcmp(image.data(), "Sony PS2 Memory Card Format ", 28) || W(0, 0x30) != 8192 || first != 41 || W(0, 0x38) != 8135)
            trouble = "not a card";
        else
            Folder("", 0, W(first, 4), 0, 0, out);
        uint32_t marked = 0;
        for (uint32_t n = 0; n < 8135 && trouble.empty(); n++)
            marked += Next(n) >> 31;
        if (trouble.empty() && marked != taken)
            trouble = std::to_string(marked) + " pieces marked, " + std::to_string(taken) + " in use";
        return out;
    }
};
Tree TreeOf(const fs::path& p, const std::string& what)
{
    Reader r;
    r.image = FileOf(p);
    Tree t = r.Read();
    Check(r.trouble.empty(), "card file, " + what + ": " + r.trouble);
    return t;
}
// The check bytes as the rules say, worked out bit by bit: with them one wrong bit can be found.
bool ChecksRight(const Data& image)
{
    for (size_t p = 0; p < image.size(); p += RAW * 37)
        for (int k = 0; k < 4; k++)
        {
            int line[7][2]{}, column[3][2]{};
            for (int n = 0; n < 128; n++)
                for (int b = 0; b < 8; b++)
                    if (image[p + k * 128 + n] >> b & 1)
                    {
                        for (int l = 0; l < 7; l++)
                            line[l][n >> l & 1] ^= 1;
                        for (int c = 0; c < 3; c++)
                            column[c][b >> c & 1] ^= 1;
                    }
            uint8_t want[3] = {0x77, 0x7F, 0x7F};
            for (int l = 0; l < 7; l++)
                want[1] ^= (uint8_t)(line[l][0] << l), want[2] ^= (uint8_t)(line[l][1] << l);
            for (int c = 0; c < 3; c++)
                want[0] ^= (uint8_t)(column[c][0] << c | column[c][1] << (4 + c));
            if (std::memcmp(want, &image[p + 512 + k * 3], 3))
                return false;
        }
    return true;
}

void TestCalls(const fs::path& at)
{
    const fs::path file = at / "calls" / "card1.ps2";
    Card c;
    std::string why;
    c.clock = [] { return 1798000000ll; }; // Dec 23 2026, 04:26:40 at Greenwich: 13:26:40 in Japan
    Check(c.Open("/A", 1) == Card::NO_CARD && c.Delete("/A") == Card::NO_CARD && c.Format() == Card::NO_CARD, "no card");
    Check(c.Insert(file, why) && why.empty() && c.Formatted() && c.Free() == 7999 && !fs::exists(file), "a new card is empty and costs no file");
    Check(c.Open("/GAME/save", RW_NEW) == Card::NO_ENTRY && c.Open("GAME", Card::NEW_FOLDER) == 0 && c.Open("/GAME", Card::NEW_FOLDER) == Card::NO_ENTRY, "folders");
    Check(!fs::exists(file), "a folder alone waits");
    const Data a = Some(5000, 1), b = Some(1024, 2);
    Check(Save(c, "/GAME/save", a) == 0 && fs::file_size(file) == 8650752 && !fs::exists(at / "calls" / "card1.ps2.new"), "a closed file is on the disk");
    Check(TreeOf(file, "one save") == Tree{{"/GAME", {'f'}}, {"/GAME/save", a}} && ChecksRight(FileOf(file)), "one save, read by the second reader");
    Check(c.Free() == 7999 - 1 - 1 - 1 - 5, "what a folder, its entry and 5,000 bytes take"); // (both folders grew by a piece)
    Card::Entry e;
    Check(c.Info("/GAME/save", e) == 0 && e.length == 5000 && e.mode == 0x8497 && e.created == Card::Time{0, 40, 26, 13, 23, 12, 0xEA, 7}, "the entry: length, bits, Japan's time");
    // The current folder, and ways to write a path.
    Check(c.Folder() == "/" && c.ChangeFolder("GAME") == 0 && c.Folder() == "/GAME" && Load(c, "save") == a && Load(c, "./../GAME//save") == a && c.ChangeFolder("save") == Card::NO_ENTRY, "current folder");
    Check(c.ChangeFolder("../..") == 0 && c.Folder() == "/", "above the root is the root");
    // Reading and writing in the middle, over the end, past the end.
    const int32_t f = c.Open("/GAME/save", 3);
    uint8_t got[64];
    Check(c.Seek(f, 1020, 0) == 1020 && c.Read(f, got, 8) == 8 && !std::memcmp(got, &a[1020], 8) && c.Seek(f, -10, 2) == 4990 && c.Read(f, got, 64) == 10 && c.Read(f, got, 64) == 0, "reads over a border and at the end");
    Check(c.Seek(f, -99999, 1) == 0 && c.Seek(f, 1, 7) == Card::DENIED && c.Seek(f, 6500, 0) == 6500 && c.Write(f, "xyz", 3) == 3 && c.Close(f) == 0, "a write past the end");
    Data longer = a;
    longer.resize(6500), longer.insert(longer.end(), {'x', 'y', 'z'});
    Check(Load(c, "/GAME/save") == longer && TreeOf(file, "a gap")["/GAME/save"] == longer, "the gap reads as zeros");
    // Rights, numbers, names.
    Check(c.Read(f, got, 1) == Card::DENIED && c.Close(f) == Card::DENIED && c.Close(-1) == Card::DENIED && c.Close(99) == Card::DENIED, "a closed number");
    const int32_t r = c.Open("/GAME/save", 1);
    Check(c.Write(r, "x", 1) == Card::DENIED && c.Delete("/GAME/save") == Card::DENIED, "a file opened to read is not written, an open one not deleted");
    c.Close(r);
    Check(c.Open("/GAME", 1) == Card::NO_ENTRY && c.Open("/", 1) == Card::NO_ENTRY && c.Open("/GAME/a*", RW_NEW) == Card::NO_ENTRY && c.Open("/GAME/\x01", RW_NEW) == Card::NO_ENTRY, "names that are none");
    int32_t many[6];
    for (int n = 0; n < 6; n++)
        many[n] = c.Open("/GAME/save", 1);
    Check(many[4] == 4 && many[5] == Card::TOO_MANY, "five files at once");
    for (int n = 0; n < 5; n++)
        c.Close(n);
    e.mode = Card::M_READ | Card::M_HIDDEN;
    Check(c.SetInfo("/GAME/save", Card::C_MODE, e) == 0 && c.Info("/GAME/save", e) == 0 && e.mode == 0xA011 && c.Open("/GAME/save", 3) == Card::DENIED && c.Delete("/GAME/save") == Card::DENIED, "a protected file");
    e.mode = 7;
    c.SetInfo("/GAME/save", Card::C_MODE, e);
    e.name = "a name of far more than thirty-one letters";
    Check(c.SetInfo("/GAME/save", Card::C_NAME, e) == 0 && Load(c, "/GAME/" + e.name) == longer && c.Info("/GAME/save", e) == Card::NO_ENTRY, "a long name, cut the same way each time");
    e.name = "b";
    Save(c, "/GAME/b", b);
    Check(c.SetInfo("/GAME/a name of far more than thirty-on", Card::C_NAME, e) == Card::DENIED, "a name that is taken");
    // Lists.
    std::vector<Card::Entry> l;
    Check(c.List("/GAME/*", false, 3, l) == 3 && l[0].name == "." && l[1].name == ".." && c.List("", true, 3, l) == 1 && l[0].name == "b" && l[0].length == 1024 && c.List("", true, 3, l) == 0, "a list in two parts");
    Check(c.List("/GAME/?", false, 9, l) == 2 && c.List("/*", false, 9, l) == 3 && l[2].name == "GAME" && c.List("/GAME", false, 9, l) == 1 && (l[0].mode & 0x20) && c.List("/NO/*", false, 9, l) == Card::NO_ENTRY && c.List("/N*", false, 9, l) == 0, "patterns");
    Check(c.FreeEntries("/GAME") == 0 && c.FreeEntries("/") == 1 && c.FreeEntries("/x") == Card::NO_ENTRY, "room in a folder");
    // Away again.
    Check(c.Delete("/GAME") == Card::NOT_EMPTY && c.Delete("/GAME/b") == 0 && c.Delete("/GAME/b") == Card::NO_ENTRY && c.Delete("/") == Card::DENIED, "a folder with something in it stays");
    Check(c.Delete("/GAME/a name of far more than thirty-on") == 0 && c.ChangeFolder("/GAME") == 0 && c.Delete("/GAME") == 0 && c.Folder() == "/", "an empty one goes");
    Check(TreeOf(file, "deletions wait").size() == 3, "deletions alone wait");
    for (int n = 0; n < 1799; n++)
        c.HalfPicture();
    Check(TreeOf(file, "1799 half pictures").size() == 3, "for half a minute");
    c.HalfPicture();
    Check(TreeOf(file, "1800 half pictures").empty() && c.Free() == 7998, "and no longer");
    Check(Save(c, "/x", b) == 0 && c.Format() == 0 && TreeOf(file, "formatted").empty() && c.Free() == 7999, "formatted");
    Check(c.Unformat() == 0 && !c.Formatted() && c.Present() && c.Open("/x", RW_NEW) == Card::NO_FORMAT && c.List("/*", false, 9, l) == Card::NO_FORMAT, "unformatted");
    Card again;
    Check(again.Insert(file, why) && again.Present() && !again.Formatted() && again.Format() == 0 && Save(again, "/y", b) == 0 && TreeOf(file, "formatted again").size() == 1, "an unformatted card can be formatted");
    Check(c.Eject() && !c.Present(), "taken out");
}

void TestFullCard(const fs::path& at)
{
    Card c;
    std::string why;
    c.Insert(at / "full.ps2", why);
    const int32_t f = c.Open("/big", RW_NEW);
    const Data part = Some(100000, 3);
    uint32_t written = 0;
    int32_t v;
    while ((v = c.Write(f, part.data(), (uint32_t)part.size())) > 0)
        written += (uint32_t)v;
    const uint32_t left = c.Free();
    Check(v == Card::FULL && written == 8100000 && left == 7998 - 7911 && c.Write(f, part.data(), left * 1024 + 1024 - written % 1024 + 1) == Card::FULL && c.Free() == left, "a full card takes nothing of what doesn't fit");
    Check(c.Write(f, part.data(), left * 1024 + 1024 - written % 1024) > 0 && c.Free() == 0 && c.Write(f, "x", 1) == Card::FULL && c.Open("/more", RW_NEW) >= 0 && c.Open("/D", Card::NEW_FOLDER) == Card::FULL, "to the last byte");
    Check(c.Open("/more2", RW_NEW) == Card::FULL && c.Free() == 0, "the root can't grow past the limit either (the pieces above 8,000 stay unused)");
    Check(c.Close(f) == 0 && TreeOf(at / "full.ps2", "full").size() == 2, "a full card is whole");
    c.Close(1);
    Check(c.Delete("/big") == 0 && c.Free() == 7998, "all of it comes back");
    {   // Blocks the card lists as bad are never given out. Pieces 0 to 6 lie in block 5 (clusters 40 to 47, files from 41 on).
        const fs::path p = at / "bad.ps2";
        Card one;
        one.Insert(p, why), Save(one, "/a", Some(10, 1)), one.Eject();
        Data image = FileOf(p);
        const auto in_block = [&](const Data& d) {
            Reader r;
            r.image = d;
            uint32_t taken = 0;
            for (uint32_t n = 0; n < 7; n++)
                taken += r.Next(n) >> 31;
            return taken;
        };
        const uint32_t before = in_block(image), block = 5;
        std::memcpy(&image[0xD0], &block, 4); // the first word of the list of bad blocks (superblock 0xD0)
        PutFile(p, image);
        Card two;
        const bool in = two.Insert(p, why);
        Check(in && Save(two, "/b", Some(3000, 2)) == 0 && two.Eject(), "a card with a bad block takes a save");
        const uint32_t after = in_block(FileOf(p));
        Check(before >= 2 && before < 7 && after == before, "nothing new in the bad block: " + std::to_string(before) + " pieces there before, " + std::to_string(after) + " after");
    }
}

// Random files and folders, the same in a model; the file on the disk must be the model at every close.
void TestRandom(const fs::path& at)
{
    for (uint32_t seed = 1; seed <= 3; seed++)
    {
        const fs::path file = at / ("random" + std::to_string(seed) + ".ps2");
        std::mt19937 r(seed);
        Card c;
        std::string why;
        c.Insert(file, why);
        Tree model;
        bool same = true;
        int closes = 0;
        for (int n = 0; n < 400 && same; n++)
        {
            std::string path;
            for (uint32_t deep = 1 + r() % 3; deep; deep--)
                path += "/" + std::string(1, (char)('a' + r() % 4));
            const auto it = model.find(path);
            const std::string above = path.substr(0, path.rfind('/'));
            const bool inside = above.empty() || (model.contains(above) && model[above] == Data{'f'});
            const auto below = model.upper_bound(path + "/");
            const bool filled = below != model.end() && below->first.starts_with(path + "/");
            switch (r() % 8)
            {
            case 0: case 1: case 2:
                same = (c.Open(path, Card::NEW_FOLDER) == 0) == (inside && it == model.end());
                if (inside && it == model.end())
                    model[path] = {'f'};
                break;
            case 3: case 4:
                same = (c.Delete(path) == 0) == (it != model.end() && !filled);
                if (it != model.end() && !filled)
                    model.erase(path);
                break;
            default:
                if (closes >= 14 || (it != model.end() && it->second == Data{'f'}))
                    break;
                const uint32_t size = 2 + r() % 20000, start = r(); // (drawn one after the other: as arguments the order is the compiler's own)
                const Data d = Some(size, start);
                same = (Save(c, path, d, 1 + r() % 5000) == 0) == inside;
                if (inside)
                {
                    model[path] = d, closes++;
                    for (int k = 0; k < 61; k++) // (what was deleted meanwhile waits for a second of quiet)
                        c.HalfPicture();
                    same = same && TreeOf(file, "random") == model;
                }
            }
        }
        for (const auto& [path, d] : model)
            if (d != Data{'f'})
                same = same && Load(c, path) == d;
        for (int k = 0; k < 1801; k++)
            c.HalfPicture();
        same = c.Eject() && !c.dropped && same && TreeOf(file, "random, at the end") == model;
        Check(same && closes > 5, "random files and folders " + std::to_string(seed));
    }
}

// The heart of it: a save is replaced as games do it, and at every single step the disk is full, or the program is ended.
void TestNothingIsLost(const fs::path& at)
{
    const fs::path file = at / "kept.ps2", spare = at / "kept.ps2.new";
    const Data old = Some(9000, 7), other = Some(300, 8), fresh = Some(12000, 9);
    std::string why;
    {
        Card c;
        c.Insert(file, why);
        c.Open("/G", Card::NEW_FOLDER);
        Save(c, "/G/save", old), Save(c, "/G/other", other);
    }
    const Data before = FileOf(file);
    const Tree was = TreeOf(file, "before"), will = {{"/G", {'f'}}, {"/G/save", fresh}, {"/G/other", other}};
    int steps = 0;
    for (const Card::Step kind : {Card::FAIL, Card::GONE})
        for (int at_step = 0; at_step < 14; at_step++)
        {
            const std::string what = std::string(kind == Card::FAIL ? "disk full" : "program ended") + " at step " + std::to_string(at_step);
            PutFile(file, before);
            fs::remove(spare);
            Card c;
            c.Insert(file, why);
            int seen = 0;
            c.before_step = [&](int step) { return seen++, step == at_step ? kind : Card::GO; };
            const int32_t reader = c.Open("/G/other", 1), half = c.Open("/G/half", RW_NEW);
            c.Write(half, "half", 4);
            const bool deleted = c.Delete("/G/save") == 0;
            const int32_t v = Save(c, "/G/save", fresh);
            steps = std::max(steps, seen);
            const bool hit = at_step < seen;
            if (kind == Card::FAIL && hit)
            {
                Check(deleted && v == Card::FULL && !c.problem.empty() && FileOf(file) == before && !fs::exists(spare), what + ": an error, and the old file stays");
                Check(Load(c, "/G/save") == old && c.Write(half, "x", 1) == Card::DENIED && c.Close(half) == Card::DENIED && c.Info("/G/half", *std::make_unique<Card::Entry>()) == Card::NO_ENTRY, what + ": the card says what the disk says");
                uint8_t b[300];
                Check(c.Read(reader, b, 300) == 300 && !std::memcmp(b, other.data(), 300), what + ": a file open to read goes on");
                c.before_step = nullptr;
                Check(Save(c, "/G/save", fresh) == 0 && Load(c, "/G/save") == fresh && c.Eject() && TreeOf(file, what) == will, what + ": the next try works");
                continue;
            }
            if (hit)
            {
                // Somebody else opens the card afterwards.
                Card next;
                Check(FileOf(file) == before && next.Insert(file, why) && Load(next, "/G/save") == old, what + ": the old save is there");
                Check(Save(next, "/G/save", fresh) == 0 && !fs::exists(spare) && TreeOf(file, what) == will, what + ": and can be replaced");
                next.Eject();
                c.before_step = [](int) { return Card::GONE; };
                continue;
            }
            Tree now = TreeOf(file, what);
            now.erase("/G/half");
            Check(v == 0 && now == will, what + ": beyond the last step it is there");
        }
    Check(steps == 12, "steps of one save: " + std::to_string(steps)); // the new file, nine parts, the disk's word, the exchange
    // Ended after the old save was deleted and before the new one was closed.
    PutFile(file, before);
    {
        Card c;
        c.Insert(file, why);
        c.before_step = [](int) { return Card::GONE; };
        c.Delete("/G/save");
        c.Write(c.Open("/G/save", RW_NEW), fresh.data(), 5000);
        for (int n = 0; n < 200; n++)
            c.HalfPicture(); // (a file is being written: no quiet)
        Check(FileOf(file) == before, "deleted, half written, ended: nothing has happened to the old one");
    }
    {   // While a file is being written nothing is written quietly, however long it takes: its close decides.
        int steps = 0; // (before the card: the card's end still writes, and counts here)
        Card c;
        c.Insert(file, why);
        c.before_step = [&](int) { return steps++, Card::GO; };
        const int32_t w = c.Open("/G/slow", RW_NEW);
        c.Write(w, fresh.data(), 5000);
        for (int n = 0; n < 200; n++)
            c.HalfPicture();
        Check(w >= 0 && steps == 0 && FileOf(file) == before, "a file being written: no quiet writing");
    }
    // The card is taken out at the same moments (the player ends the program): never half a save.
    for (const bool cut : {false, true})
        for (const char* const what : {"half written", "deleted, half written", "deleted"})
        {
            PutFile(file, before);
            Card c;
            c.Insert(file, why);
            const bool half = *what == 'h' || std::string(what).size() > 7;
            if (*what == 'd')
                c.Delete("/G/save");
            if (half)
                c.Write(c.Open("/G/save", RW_NEW | Card::TRUNCATE), fresh.data(), 5000);
            Check(c.Waits() && !c.Quiet() && c.Eject(cut), std::string(what) + ": there is something unfinished");
            Check(c.dropped && FileOf(file) == before, std::string(what) + ", taken out: the old save is there");
        }
    PutFile(file, before);
    {   // Quiet: half a second after the last change, not before
        Card c;
        c.Insert(file, why);
        for (int n = 0; n < 40; n++)
            c.HalfPicture();
        const bool quiet = c.Quiet();
        Save(c, "/G/save", fresh);
        int n = 0;
        while (!c.Quiet() && n < 100)
            c.HalfPicture(), n++;
        Check(quiet && !c.Waits() && n == 30, "quiet again after " + std::to_string(n));
    }
    PutFile(file, before);
    {   // The reason of a failure is forgotten once a write works, so that the next failure can be told again.
        Card c;
        c.Insert(file, why);
        bool full = true;
        c.before_step = [&](int) { return full ? Card::FAIL : Card::GO; };
        const bool first = Save(c, "/G/save", fresh) != 0 && !c.problem.empty();
        full = false;
        Check(first && Save(c, "/G/save", fresh) == 0 && c.problem.empty(), "a write that works: no problem any more");
    }
    PutFile(file, before);
    Check(TreeOf(file, "as before") == was, "as before");
    // A deletion that the disk refuses stays wanted.
    {
        Card c;
        c.Insert(file, why);
        bool full = true;
        int tries = 0;
        c.before_step = [&](int step) { return tries += step == 0, full ? Card::FAIL : Card::GO; };
        c.Delete("/G/other");
        for (int n = 0; n < 1900; n++) // (half a minute: a new save may still come)
            c.HalfPicture();
        Check(tries == 1 && FileOf(file) == before && Load(c, "/G/other") == Data{0xBA, 0xD0}, "tried once, then a pause");
        full = false;
        for (int n = 0; n < 700; n++)
            c.HalfPicture();
        Check(tries == 2 && TreeOf(file, "a late deletion").size() == 2, "and done later");
    }
    // A disk that can't exchange files at once: the old one is gone, the new one whole, or not whole.
    fs::rename(file, spare);
    {
        Card c;
        Check(c.Insert(file, why) && fs::exists(file) && !fs::exists(spare) && Load(c, "/G/save") == old, "the left-over is the card");
    }
    fs::rename(file, spare);
    Data torn = FileOf(spare);
    std::memset(&torn[torn.size() / 2 + 5], 0x5A, 4000);
    PutFile(spare, torn);
    {
        Card c;
        std::vector<Card::Entry> l;
        Check(c.Insert(file, why) && !fs::exists(file) && c.List("/*", false, 9, l) == 2, "half a left-over isn't");
    }
#if !defined(_WIN32)
    // A real refusal, not a pretended one: files may not grow above 3 MB.
    PutFile(file, before);
    rlimit was_limit{};
    getrlimit(RLIMIT_FSIZE, &was_limit);
    auto* const was_signal = std::signal(SIGXFSZ, SIG_IGN);
    const rlimit small{3u << 20, was_limit.rlim_max};
    Card c;
    c.Insert(file, why);
    setrlimit(RLIMIT_FSIZE, &small);
    const int32_t v = Save(c, "/G/save", fresh);
    setrlimit(RLIMIT_FSIZE, &was_limit);
    std::signal(SIGXFSZ, was_signal);
    Check(v == Card::FULL && FileOf(file) == before && !fs::exists(spare) && Load(c, "/G/save") == old, "the system refuses a big file");
#endif
}

// Files that stay open for long, saves that are replaced slowly, and another program that holds the card's file (LANE-RULES "Saves" 7 to 10).
void TestSlowSaves(const fs::path& at)
{
    const fs::path folder = at / "slow", file = folder / "card.ps2";
    fs::create_directories(folder);
    const Data old = Some(9000, 21), fresh = Some(12000, 22), other = Some(500, 23);
    std::string why;
    {
        Card c;
        c.Insert(file, why), Save(c, "/save", old), Save(c, "/other", other);
    }
    const Data before = FileOf(file);
    const auto rounds = [](Card& c, int n) { while (n--) c.HalfPicture(); };
    const auto on_disk = [&](const std::string& path) { // what the next start would find
        const fs::path copy = at / "slow_copy.ps2";
        PutFile(copy, FileOf(file));
        Card c;
        std::string w;
        return c.Insert(copy, w) ? Load(c, path) : Data{0xBA, 0xD0};
    };
    for (const bool deleted : {false, true})
    {
        const std::string way = deleted ? " (deleted first)" : " (truncated)";
        {   // begun anew over an older save and not closed: half a minute, and Stop doesn't put it there
            PutFile(file, before);
            Card c;
            c.Insert(file, why);
            if (deleted)
                c.Delete("/save");
            const int32_t f = c.Open("/save", RW_NEW | Card::TRUNCATE);
            c.Write(f, fresh.data(), 3000);
            rounds(c, 1700);
            Check(FileOf(file) == before && !c.Quiet(), "a save begun anew waits for its close" + way);
            Check(Save(c, "/icon", other) == 0 && FileOf(file) == before, "also when another file is closed meanwhile" + way);
            c.Write(f, &fresh[3000], 9000);
            Check(c.Close(f) == 0 && on_disk("/save") == fresh && on_disk("/icon") == other && !c.Waits(), "its close writes everything" + way);
        }
        for (const bool cut : {false, true})
        {
            PutFile(file, before);
            Card c;
            c.Insert(file, why);
            if (deleted)
                c.Delete("/save");
            c.Write(c.Open("/save", RW_NEW | Card::TRUNCATE), fresh.data(), 3000);
            rounds(c, 100); // (at rest, but only half there)
            c.ending = true;
            rounds(c, 5000); // (the console runs on for a while, faster than its own time)
            Check(c.Eject(cut) && c.dropped && FileOf(file) == before, "Stop leaves the whole old save" + way);
        }
        PutFile(file, before);
        Card c;
        c.Insert(file, why);
        if (deleted)
            c.Delete("/save");
        c.Write(c.Open("/save", RW_NEW | Card::TRUNCATE), fresh.data(), 3000);
        rounds(c, 1801);
        Check(on_disk("/save") == Data(fresh.begin(), fresh.begin() + 3000) && !c.Waits(), "never closed: there after half a minute" + way);
    }
    {   // kept open and changed in place: every five seconds, counted from the last time; and once more on Stop, when it is at rest
        PutFile(file, before);
        Card c;
        c.Insert(file, why);
        int writes = 0;
        c.before_step = [&](int step) { return writes += step == 0, Card::GO; };
        const int32_t f = c.Open("/save", Card::READ | Card::WRITE);
        for (int n = 0; n < 1500; n++)
            c.Seek(f, 100, 0), c.Write(f, &n, 4), c.HalfPicture();
        Check(writes == 5 && on_disk("/save").size() == old.size(), "a file written all the time: " + std::to_string(writes) + " times in 25 seconds");
        c.Seek(f, 0, 0), c.Write(f, "last", 4), rounds(c, 30);
        Check(c.Quiet() && c.Eject() && !c.dropped && on_disk("/save")[0] == 'l', "and once more on Stop");
        c.Insert(file, why);
        c.Write(c.Open("/save", Card::READ | Card::WRITE), "half", 4);
        Check(!c.Quiet() && c.Eject(true) && c.dropped && on_disk("/save")[0] == 'l', "but not in the middle of it");
    }
    for (const bool cut : {false, true}) // the old save deleted, its icon closed, the new save not begun
    {
        PutFile(file, before);
        Card c;
        c.Insert(file, why);
        c.Delete("/save"), Save(c, "/icon", other);
        rounds(c, 20);
        Check(FileOf(file) == before, "a deleted save that may come back: a closed file beside it waits");
        if (cut)
            Check(c.Eject(true) && c.dropped && FileOf(file) == before, "ended there: the old save is there");
        else
        {
            rounds(c, 60);
            Check(on_disk("/icon") == other && on_disk("/save") == Data{0xBA, 0xD0}, "a second of quiet: both are done");
        }
    }
    {   // the new save written under another name, then the old one deleted and the new one renamed
        PutFile(file, before);
        Card c;
        c.Insert(file, why);
        Save(c, "/new", fresh), c.Delete("/save");
        Card::Entry e{};
        e.name = "save";
        const Data between = FileOf(file);
        Check(c.SetInfo("/new", Card::C_NAME, e) == 0 && FileOf(file) == between, "renamed");
        rounds(c, 61);
        Check(on_disk("/save") == fresh, "a save that got its name by renaming is there after a second");
    }
    // Another program holds the card's file.
    PutFile(file, before);
    {
        Card c;
        c.Insert(file, why);
        g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.filename() == "card.ps2"; };
        const auto beside = [&] {
            int n = 0;
            for (const auto& e : fs::directory_iterator(folder))
                n += e.path().filename().string().starts_with("card.ps2.unsaved-");
            return n;
        };
        Check(Save(c, "/save", fresh) == 0 && c.kept && !c.problem.empty() && FileOf(file) == before && beside() == 1 && Load(c, "/save") == fresh, "held: the program goes on, the new card lies beside");
        rounds(c, 700);
        Check(c.kept && beside() == 1 && c.Waits(), "tried again, one file beside it");
        g_saveFileFailRename = nullptr;
        rounds(c, 400);
        Check(!c.kept && c.problem.empty() && beside() == 0 && on_disk("/save") == fresh, "free again: in its place");
        g_saveFileFailRename = [](const fs::path&, const fs::path& to) { return to.filename() == "card.ps2"; };
        const auto begin = std::chrono::steady_clock::now();
        Check(Save(c, "/save", old) == 0 && !c.Eject(false, 300) && c.kept, "held until the end");
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        Check(took < 2, "and nobody waits long: " + std::to_string(took));
        Card next;
        Check(next.Insert(file, why) && !next.note.empty() && Load(next, "/save") == old, "still held at the next start: the newer card is used");
        next.Eject();
        g_saveFileFailRename = nullptr;
        Check(next.Insert(file, why) && !next.note.empty() && Load(next, "/save") == old && on_disk("/save") == old && beside() == 0, "the start after that puts it in its place");
        Check(next.Insert(file, why) && next.note.empty(), "and has nothing more to say");
    }
}

void TestForeignFiles(const fs::path& at)
{
    const fs::path file = at / "foreign.ps2";
    Card c;
    std::string why;
    std::vector<Card::Entry> l;
    const auto refused = [&](const Data& d, const std::string& what) {
        PutFile(file, d);
        why.clear();
        const bool in = c.Insert(file, why);
        Check(!in && !why.empty() && !c.Present() && c.Open("/x", RW_NEW) == Card::NO_CARD && c.Format() == Card::NO_CARD && c.Eject() && FileOf(file) == d, what + " is refused and left alone");
    };
    refused(Some(1000, 1), "a small file");
    refused({}, "an empty file");
    refused(Data(8388608), "a card without check bytes");
    refused(Some(8650752, 2), "noise of the right size");
    fs::remove(file);
    fs::create_directory(file);
    Check(!c.Insert(file, why) && !c.Present(), "a folder is refused");
    fs::remove(file);
    c.Insert(file, why);
    c.Open("/G", Card::NEW_FOLDER);
    for (int n = 0; n < 12; n++)
        Save(c, "/G/f" + std::to_string(n), Some(3000, n));
    c.Eject();
    const Data good = FileOf(file);
    for (const uint32_t field : {0x28u, 0x2Au, 0x2Cu, 0x30u, 0x34u, 0x38u, 0x3Cu, 0x40u, 0x44u, 0x50u, 0x150u})
        for (const uint32_t v : {0u, 0xFFFFFFFFu, 0x7FFFFFFFu, 8191u})
        {
            Data d = good;
            std::memcpy(&d[field], &v, field == 0x150 ? 1 : field < 0x30 ? 2 : 4);
            PutFile(file, d);
            if (c.Insert(file, why)) // (some of these still make sense)
                c.List("/G/*", false, 99, l), Load(c, "/G/f3"), Save(c, "/G/new", Some(5000, 1));
            else
                Check(FileOf(file) == d, "a broken description is left alone");
            c.before_step = [](int) { return Card::FAIL; };
            c.Eject();
            c.before_step = nullptr;
        }
    // Wrong tables, entries, lengths: nothing may crash, hang or leave the card (the checkers watch).
    std::mt19937 r(5);
    int opened = 0;
    for (int n = 0; n < 150; n++)
    {
        Data d = good;
        for (int k = 0; k < 30; k++)
        {
            const uint32_t cluster = std::array<uint32_t, 4>{8, 9, (uint32_t)(41 + r() % 12), 9}[r() % 4], at_byte = (uint32_t)(r() % 256 * 4);
            const uint32_t v = std::array<uint32_t, 5>{(uint32_t)r(), (uint32_t)(0x80000000u | r() % 9000), 0xFFFFFFFFu, (uint32_t)(r() % 64), 0x7FFFFFFFu}[r() % 5];
            std::memcpy(&d[(cluster * 2 + at_byte / 512) * RAW + at_byte % 512], &v, 4);
        }
        PutFile(file, d);
        if (!c.Insert(file, why))
            continue;
        opened++;
        c.before_step = [](int) { return Card::FAIL; };
        c.List("/*", false, 50, l), c.List("/G/*", false, 5000, l);
        for (int k = 0; k < 12; k++)
        {
            const std::string name = "/G/f" + std::to_string(k);
            uint8_t b[4000];
            const int32_t f = c.Open(name, 3);
            c.Read(f, b, sizeof b), c.Seek(f, (int32_t)(r() % 20000), 0), c.Write(f, b, 3000), c.Close(f);
            if (k & 1)
                c.Delete(name);
        }
        c.Open("/G/H", Card::NEW_FOLDER), Save(c, "/G/H/x", Some(100, 1)), c.Delete("/G"), c.FreeEntries("/G"), c.Eject();
        c.before_step = nullptr;
    }
    Check(opened > 10, "broken cards that were opened: " + std::to_string(opened));
    // A write that another program's driver left half done: the block is taken from the backup.
    Data d = good;
    const size_t journal = (size_t)1022 * 16 * RAW, backup = (size_t)1023 * 16 * RAW, block = (size_t)5 * 16 * RAW;
    std::memcpy(&d[backup], &d[block], 16 * RAW), std::memset(&d[block], 0, 16 * RAW);
    const uint32_t five = 5;
    std::memcpy(&d[journal], &five, 4);
    PutFile(file, d);
    Check(c.Insert(file, why) && c.List("/G/*", false, 99, l) == 14 && Load(c, "/G/f11") == Some(3000, 11) && c.Eject() && FileOf(file)[journal] == 0, "a half done write is finished");
}
// Changes one field of every file entry with this name in a card file on the disk (as another program, or a broken disk, could).
int Patch(const fs::path& file, const char* name, uint32_t offset, uint32_t value)
{
    Data d = FileOf(file);
    int n = 0;
    for (size_t p = 0; p + RAW <= d.size(); p += RAW) // an entry fills one page
    {
        uint16_t mode;
        std::memcpy(&mode, &d[p], 2);
        if ((mode & 0x8010) == 0x8010 && !std::strncmp((const char*)&d[p + 64], name, 32))
            std::memcpy(&d[p + offset], &value, 4), n++;
    }
    PutFile(file, d);
    return n;
}
// Review of #159 (rev-ps2sys): an entry that names the root's piece, and gaps that must read as zeros.
void TestBrokenEntries(const fs::path& at)
{
    std::string why;
    for (const bool truncate : {false, true}) // a file entry whose first piece is 0, the root's: deleted, or opened with TRUNCATE
    {
        const fs::path file = at / (truncate ? "root2.ps2" : "root1.ps2");
        {
            Card c;
            c.Insert(file, why), c.Open("/G", Card::NEW_FOLDER), Save(c, "/G/f", Some(4, 1)), Save(c, "/G/keep", Some(4, 2));
        }
        const std::string way = truncate ? " (truncated)" : " (deleted)";
        Card c;
        uint8_t got[4];
        const int32_t f = Patch(file, "f", 16, 0) == 1 && c.Insert(file, why) ? c.Open("/G/f", Card::READ | Card::WRITE) : -1;
        Check(f >= 0 && c.Write(f, "xy", 2) == Card::DENIED && c.Read(f, got, 4) == Card::DENIED && c.Close(f) == Card::OK, "a broken entry naming the root: no write, no read" + way);
        Check(truncate ? Save(c, "/G/f", Some(9, 3)) == Card::OK && Load(c, "/G/f") == Some(9, 3) : c.Delete("/G/f") == Card::OK, "it can be done away with" + way);
        Save(c, "/new", Some(3000, 4)), c.Eject();
        Card again;
        Check(again.Insert(file, why) && Load(again, "/G/keep") == Some(4, 2) && Load(again, "/new") == Some(3000, 4), "the root stays, the card can be read again" + way + ": " + why);
    }
    for (const bool write : {false, true}) // second review of #159 (rev-ps2sys2): the file's first piece is fine, but its link leads into piece 0
    {
        const fs::path file = at / (write ? "chain2.ps2" : "chain1.ps2");
        {
            Card c;
            c.Insert(file, why), c.Open("/G", Card::NEW_FOLDER), Save(c, "/G/f", Some(4, 5)), Save(c, "/G/keep", Some(4, 6));
        }
        Data d = FileOf(file);
        const auto byte = [](uint32_t cluster, uint32_t offset) { return (size_t)(cluster * 2 + offset / 512) * RAW + offset % 512; };
        const auto u32 = [&](size_t a) { uint32_t v; std::memcpy(&v, &d[a], 4); return v; };
        uint32_t first = ~0u;
        for (size_t p = 0; p + RAW <= d.size(); p += RAW) // f's first piece, from its entry
            if ((u32(p) & 0x8010) == 0x8010 && !std::strncmp((const char*)&d[p + 64], "f", 32))
                first = u32(p + 16);
        const uint32_t table = u32(byte(u32(0x50), 0)), link = 0x80000000; // the first table of pieces; "taken, next is piece 0"
        if (first < 256)
            std::memcpy(&d[byte(table, first * 4)], &link, 4);
        PutFile(file, d);
        const std::string way = write ? " (2,000 bytes written)" : " (deleted)";
        Card c;
        bool done = first < 256 && c.Insert(file, why);
        if (write)
        {
            const int32_t f = c.Open("/G/f", Card::READ | Card::WRITE);
            done = done && c.Write(f, Some(2000, 7).data(), 2000) == 2000 && c.Close(f) == Card::OK && Load(c, "/G/f") == Some(2000, 7);
        }
        else
            done = done && c.Delete("/G/f") == Card::OK;
        Save(c, "/new", Some(3000, 8)), c.Eject();
        Card again;
        Check(done && again.Insert(file, why) && Load(again, "/G/keep") == Some(4, 6) && Load(again, "/new") == Some(3000, 8),
              "a link into the root's piece ends the chain: the root stays" + way + ": " + why);
    }
    {   // a file whose piece names itself as the next: deleted, each piece is given back once, and the card's free room is right
        const fs::path file = at / "circle.ps2";
        {
            Card c;
            c.Insert(file, why), c.Open("/G", Card::NEW_FOLDER), Save(c, "/G/f", Some(4, 5));
        }
        Data d = FileOf(file);
        const auto byte = [](uint32_t cluster, uint32_t offset) { return (size_t)(cluster * 2 + offset / 512) * RAW + offset % 512; };
        const auto u32 = [&](size_t a) { uint32_t v; std::memcpy(&v, &d[a], 4); return v; };
        uint32_t first = ~0u;
        for (size_t p = 0; p + RAW <= d.size(); p += RAW)
            if ((u32(p) & 0x8010) == 0x8010 && !std::strncmp((const char*)&d[p + 64], "f", 32))
                first = u32(p + 16);
        const uint32_t table = u32(byte(u32(0x50), 0)), link = 0x80000000 | first;
        if (first < 256)
            std::memcpy(&d[byte(table, first * 4)], &link, 4);
        PutFile(file, d);
        Card c;
        const uint32_t before = first < 256 && c.Insert(file, why) ? c.Free() : 0;
        Check(before && c.Delete("/G/f") == Card::OK && c.Free() == before + 1 && Save(c, "/G/new", Some(3000, 6)) == Card::OK,
              "a chain in a circle: deleted, the card has its room back: " + why);
    }
    {   // a piece given out again after a delete reads as zeros where nothing was written (Take zeroes it)
        Card c;
        c.Insert(at / "gap1.ps2", why), Save(c, "/a", Data(2048, 0xFF)), c.Delete("/a");
        const int32_t f = c.Open("/b", RW_NEW);
        c.Seek(f, 1500, 0), c.Write(f, "x", 1), c.Close(f);
        Data want(1500, 0);
        want.push_back('x');
        Check(Load(c, "/b") == want, "a gap in a piece that held a deleted file reads as zeros");
    }
    {   // a card from elsewhere with bytes behind a file's end in its last piece: a gap written over them reads as zeros
        const fs::path file = at / "gap2.ps2";
        {
            Card c;
            c.Insert(file, why), Save(c, "/g", Data(1024, 0xAA));
        }
        Card c;
        const int32_t f = Patch(file, "g", 4, 100) == 1 && c.Insert(file, why) ? c.Open("/g", Card::READ | Card::WRITE) : -1;
        c.Seek(f, 500, 0), c.Write(f, "y", 1), c.Close(f);
        Data want(100, 0xAA);
        want.resize(500, 0), want.push_back('y');
        Check(f >= 0 && Load(c, "/g") == want, "the old bytes behind the end don't come back in a gap");
    }
}
} // namespace

void TestCards()
{
    const Place place;
    TestCalls(place.at);
    TestFullCard(place.at);
    TestRandom(place.at);
    TestNothingIsLost(place.at);
    TestSlowSaves(place.at);
    TestForeignFiles(place.at);
    TestBrokenEntries(place.at);
}
