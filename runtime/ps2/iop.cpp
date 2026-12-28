// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch; parts follow Play! (BSD-2-Clause), whose notice is kept:
// Copyright (c) 2006-2026, Jean-Philip Desjardins (Play!)
//
// See iop.h. Written new; only the odd cases that games rely on follow Play! (BSD-2-Clause, notice in data/licenses/play.txt).
#include "iop.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "disc/disc_files.h"
#include "iop_words.h"
#include "ps2_elf.h"

namespace fs = std::filesystem;
namespace iop
{
namespace
{
constexpr uint32_t RAM = 2u << 20, CALL_BUFFER = 0x2000, CALL_SIZE = 0x4000, SERVERS = 0x8000, HEAP = 0x80000, MOST = 32u << 20;
// Services by number.
constexpr uint32_t S_FILES = 0x80000001, S_MEMORY = 0x80000003, S_LOADER = 0x80000006, S_PAD = 0x80000100, S_PAD2 = 0x80000101, S_OLD_PAD = 0x8000010F,
                   S_OLD_PAD2 = 0x8000011F, S_CARD = 0x80000400;
// The ROM's modules a program may ask for by name, and which services come with them.
struct Known { const char* name; std::vector<uint32_t> services; };
const Known KNOWN[] = {
    {"SIO2MAN", {}}, {"XSIO2MAN", {}}, {"PADMAN", {S_OLD_PAD, S_OLD_PAD2}}, {"XPADMAN", {S_PAD, S_PAD2}}, {"MCMAN", {}}, {"XMCMAN", {}},
    {"MCSERV", {S_CARD}}, {"XMCSERV", {S_CARD}}, {"LIBSD", {}}, // (LIBSD: the sound chip's library; only modules call it)
    {"CDVDMAN", {}}, {"CDVDFSV", {}}, {"XCDVDMAN", {}}, {"XCDVDFSV", {}}, // (the drive: there from the start)
};
// Free modules a program brings along whose calls are answered here until modules run (PS2-DESIGN.md 21), by the name inside them.
struct Answered { const char* name; uint32_t service; };
const Answered ANSWERED[] = {{"audsrv", Audsrv::SERVICE}, {"cdfs_driver", 0}}; // (cdfs has no calls, only a device)
// Errors: the C library's numbers, negative; the loader has its own.
constexpr int32_t E_NO_ENTRY = -2, E_IO = -5, E_BAD_FILE = -9, E_ACCESS = -13, E_NO_DEVICE = -19, E_INVALID = -22, E_TOO_MANY = -24, E_NO_SPACE = -28, E_READ_ONLY = -30,
                  E_NO_FORMAT = -47, E_NOT_EMPTY = -90, L_LINK = -200, L_NO_FILE = -203, L_NO_MEMORY = -400;
// What is kept for a program at most, so that a broken one can't fill the PC's memory: packets it hasn't taken, calls that wait (16 KB each), modules.
constexpr size_t MOST_PACKETS = 1024, MOST_WAITING = 256, MOST_MODULES = 500;
constexpr uint32_t O_FOLDER = 8;

std::string Hex(uint32_t v)
{
    char t[16];
    std::snprintf(t, sizeof t, "0x%08x", v);
    return t;
}
char Upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }
std::string Upper(std::string s)
{
    for (char& c : s)
        c = Upper(c);
    return s;
}
// "cdrom0:\\DIR\\A.IRX;1" -> device "cdrom", number 0, "/DIR/A.IRX"
struct Name { std::string device, path; int number = 0; };
Name Split(const std::string& whole)
{
    Name n;
    const size_t colon = whole.find(':');
    std::string rest = colon == std::string::npos ? whole : whole.substr(colon + 1);
    if (colon != std::string::npos)
    {
        n.device = whole.substr(0, colon);
        while (!n.device.empty() && n.device.back() >= '0' && n.device.back() <= '9')
            n.number = n.device.back() - '0', n.device.pop_back();
    }
    std::replace(rest.begin(), rest.end(), '\\', '/');
    if (const size_t version = rest.rfind(';'); version != std::string::npos)
        rest.resize(version);
    n.path = rest.starts_with('/') ? rest : "/" + rest;
    return n;
}
int32_t FromCard(int32_t v)
{
    using C = ps2::MemoryCard;
    switch (v)
    {
    case C::NO_ENTRY: return E_NO_ENTRY;
    case C::FULL: return E_NO_SPACE;
    case C::DENIED: return E_ACCESS;
    case C::NOT_EMPTY: return E_NOT_EMPTY;
    case C::TOO_MANY: return E_TOO_MANY;
    case C::NO_FORMAT: return E_NO_FORMAT;
    case C::NO_CARD: return E_NO_DEVICE;
    }
    return v;
}
} // namespace

Side::Side() : ram_(RAM) { Restart(); }

void Side::Restart()
{
    heap_.clear(), servers_.clear(), loaded_.clear(), to_main.clear(), files_.clear();
    main_packets = 0, pad_lines_ = 0, flooded = false;
    for (PadPort& p : pads_)
        p = {};
    for (ps2::MemoryCard& c : card)
        for (int f = 0; f < ps2::MemoryCard::MAX_FILES; f++)
            c.Close(f); // (what a program wrote and didn't close stays written)
    card_seen_[0] = card_seen_[1] = false;
    audsrv_ = Audsrv{}, waiting_.clear(); // (the sound chip's clock goes on)
    drive_error_ = 0, drive_stands_ = streams_ = false;
    for (const uint32_t s : {S_FILES, S_MEMORY, S_LOADER, S_DRIVE_BEGIN, S_DRIVE_SYSTEM, S_DRIVE, S_DRIVE_SEARCH, S_DRIVE_READY, S_DRIVE_READY2})
        servers_[s] = SERVERS + (uint32_t)servers_.size() * 64;
}
void Side::Miss(const std::string& what)
{
    if (missing.size() < 100 && std::find(missing.begin(), missing.end(), what) == missing.end())
        missing.push_back(what);
}
std::vector<uint8_t> Side::FromMain(uint32_t address, uint32_t size)
{
    std::vector<uint8_t> d;
    if (size > MOST)
        return d;
    d.resize(size);
    if (size && !(read_main && read_main(address, d.data(), size)))
        d.clear();
    return d;
}

// --- the wire ---
bool Side::Receive(uint32_t address, const void* data, uint32_t size, bool call)
{
    address &= 0x1FFFFFFF;
    if (address >= RAM || size > RAM - address)
        return false;
    std::memcpy(&ram_[address], data, size);
    if (call)
        Packet(address);
    return true;
}
void Side::Send(uint32_t what, const std::vector<uint32_t>& words)
{
    std::vector<uint32_t> packet = {(uint32_t)(16 + words.size() * 4), 0, what, 0};
    packet.insert(packet.end(), words.begin(), words.end());
    flooded = flooded || to_main.size() >= MOST_PACKETS;
    if (!flooded)
        to_main.push_back(std::move(packet));
}
void Side::Packet(uint32_t at)
{
    uint32_t w[16]{}; // 0 to 3 the header: sizes, where the data is, which order, an option
    std::memcpy(w, &ram_[at], std::min<size_t>(sizeof w, RAM - at));
    switch (w[2])
    {
    case 0x80000000: // the main processor's place for packets has moved
        main_packets = w[4];
        break;
    case 0x80000002: // begin: with packets (option 0), with calls (1)
        if (!w[3])
            main_packets = w[4];
        else
            Send(0x80000001, {0, 1});
        break;
    case 0x80000003: // restart, perhaps with a set of modules from the disc
    {
        const std::string set((const char*)&ram_[std::min(at + 24, RAM - 80)], strnlen((const char*)&ram_[std::min(at + 24, RAM - 80)], 80));
        Restart();
        if (!set.empty())
        {
            const std::string name = set.substr(0, w[4] < 80 ? w[4] : 80);
            Miss("a restart of the I/O processor with a set of modules: " + name);
            foreign = foreign.empty() ? name : foreign;
        }
        break;
    }
    case 0x80000009: // which address has service w[8]? 0: nobody has it
    {
        const auto s = servers_.find(w[8]);
        if (s == servers_.end())
            Miss("service " + Hex(w[8]));
        const uint32_t server = s == servers_.end() ? 0 : s->second;
        Send(0x80000008, {w[4], w[5], w[6], w[7], w[2], server, server ? CALL_BUFFER : 0, server ? CALL_BUFFER : 0});
        break;
    }
    case 0x8000000A: // call function w[8] with w[9] bytes; the answer goes to w[10], at most w[11] bytes; w[12] 0: nobody waits
    {
        Args a(&ram_[CALL_BUFFER], &ram_[CALL_BUFFER] + CALL_SIZE);
        const auto s = std::find_if(servers_.begin(), servers_.end(), [&](const auto& x) { return x.second == w[13]; });
        if (s != servers_.end() && std::any_of(waiting_.begin(), waiting_.end(), [&](const Waiting& c) { return c.service == s->first; }))
        { // a call that waits holds up the later ones to the same service, as its one server thread would
            flooded = flooded || waiting_.size() >= MOST_WAITING;
            if (flooded)
                break;
            waiting_.push_back({{}, s->first, std::move(a)});
            std::memcpy(waiting_.back().w, w, sizeof w);
            break;
        }
        wait_ = false;
        if (s != servers_.end() && !Call(s->first, w[8], a, std::min(w[9], CALL_SIZE)))
            Miss("function " + Hex(w[8]) + " of service " + Hex(s->first));
        if (wait_) // answered when the sound has made room (Sound)
        {
            waiting_.push_back({{}, s->first, std::move(a)});
            std::memcpy(waiting_.back().w, w, sizeof w);
            break;
        }
        Finish(w, a);
        break;
    }
    case 0x8000000C: // send me memory of yours: from w[8] to w[9], w[10] bytes
    {
        const uint32_t from = w[8] & 0x1FFFFFFF;
        if (from < RAM && w[10] <= RAM - from && write_main)
            write_main(w[9], &ram_[from], w[10]);
        Send(0x80000008, {w[4], w[5], w[6], w[7], w[2]});
        break;
    }
    default:
        Miss("order " + Hex(w[2]));
    }
}
bool Side::Call(uint32_t service, uint32_t function, Args& a, uint32_t size)
{
    switch (service)
    {
    case S_FILES: Files(function, a, size); break;
    case S_MEMORY: Memory(function, a); break;
    case S_LOADER: Loader(function, a); break;
    case S_CARD: Cards(function, a); break;
    case Audsrv::SERVICE: return audsrv_.Call(function, a, wait_);
    case S_DRIVE_BEGIN: case S_DRIVE_SYSTEM: case S_DRIVE: case S_DRIVE_SEARCH: case S_DRIVE_READY: case S_DRIVE_READY2: return Drive(service, function, a, size);
    default: Pads(a); break;
    }
    return true;
}

// --- memory of this side, and modules ---
void Side::Memory(uint32_t function, Args& a)
{
    if (function == 1) // give me so many bytes
    {
        const uint32_t size = std::max(256u, (std::min(U(a, 0), RAM) + 255) & ~255u);
        uint32_t at = HEAP;
        for (const auto& [where, taken] : heap_)
        {
            if (where - at >= size)
                break;
            at = where + taken;
        }
        if (size > RAM - at)
            return Set(a, 0, 0);
        heap_[at] = size;
        Set(a, 0, at);
    }
    else if (function == 2)
        Set(a, 0, heap_.erase(U(a, 0)) ? 0 : (uint32_t)-1);
    else if (function == 3) // a file into it
    {
        std::vector<uint8_t> d;
        const uint32_t to = U(a, 0) & 0x1FFFFFFF;
        const bool ok = Whole(Text(a, 4, 252), d) && to < RAM && d.size() <= RAM - to;
        if (ok)
            std::memcpy(&ram_[to], d.data(), d.size());
        Set(a, 0, ok ? 0 : (uint32_t)-1);
    }
    else
        Miss("memory service, function " + std::to_string(function));
}
bool Side::TooManyModules()
{
    if (loaded_.size() < MOST_MODULES)
        return false;
    Miss("more than " + std::to_string(MOST_MODULES) + " modules");
    return true;
}
int32_t Side::LoadModule(const std::string& name)
{
    const Name n = Split(name);
    if (n.device == "rom")
    {
        const std::string wanted = n.path.substr(1);
        for (const Known& k : KNOWN)
            if (wanted == k.name)
            {
                if (TooManyModules())
                    return L_NO_MEMORY;
                for (const uint32_t s : k.services)
                    if (!servers_.contains(s))
                        servers_[s] = SERVERS + (uint32_t)servers_.size() * 64;
                loaded_.push_back(wanted);
                return (int32_t)loaded_.size() + 31; // (the console's own come first)
            }
        Miss("module " + name);
        return L_NO_FILE;
    }
    std::vector<uint8_t> d;
    if (!Whole(name, d))
        return L_NO_FILE;
    ps2::Module m;
    std::string error;
    if (!ps2::ReadModule(d, m, error))
        return L_LINK;
    return Brought(m, name);
}
// A module the program brought along: answered here if it is one of ANSWERED, else it would have to run (the next stage).
int32_t Side::Brought(const ps2::Module& m, const std::string& from)
{
    for (const Answered& k : ANSWERED)
        if (m.name == k.name)
        {
            // It links against the libraries it wants, as on the console: a missing one (LIBSD for audsrv) and it can't start.
            for (const ps2::Library& l : m.wants)
                if (const std::string want = Upper(l.name); want == "LIBSD" && std::find(loaded_.begin(), loaded_.end(), want) == loaded_.end())
                {
                    Miss("a module that wants " + want + ", which isn't loaded: " + m.name);
                    return L_LINK;
                }
            if (TooManyModules())
                return L_NO_MEMORY;
            if (k.service && !servers_.contains(k.service))
                servers_[k.service] = SERVERS + (uint32_t)servers_.size() * 64;
            loaded_.push_back(m.name);
            return (int32_t)loaded_.size() + 31;
        }
    Miss("a module that has to run: " + m.name + " (" + from + ")");
    foreign = foreign.empty() ? m.name : foreign;
    return L_LINK;
}
void Side::Loader(uint32_t function, Args& a)
{
    switch (function)
    {
    case 0: // a module from a file
        Set(a, 0, (uint32_t)LoadModule(Text(a, 8, 252))), Set(a, 1, 0);
        break;
    case 1: // a program for the main processor
        Miss("loading a program: " + Text(a, 8, 252));
        Set(a, 0, 0);
        break;
    case 2: case 3: // a value of this side's memory: 0 a byte, 1 two, 2 four
    {
        const uint32_t at = U(a, 0) & 0x1FFFFFFF, size = 1u << std::min(U(a, 1), 2u);
        uint32_t v = 0;
        if (at < RAM && size <= RAM - at)
            function == 2 ? std::memcpy(&ram_[at], &a[8], size) : std::memcpy(&v, &ram_[at], size);
        Set(a, 0, v);
        break;
    }
    case 6: // a module that lies in this side's memory
    {
        const uint32_t at = U(a, 0) & 0x1FFFFFFF;
        ps2::Module m;
        std::string error;
        if (at < RAM && ps2::ReadModule(ps2::Bytes(&ram_[at], RAM - at), m, error))
            Set(a, 0, (uint32_t)Brought(m, "from the program itself"));
        else
            Miss("a module that can't be read: " + error), Set(a, 0, (uint32_t)L_LINK);
        Set(a, 1, 0);
        break;
    }
    case 9: // is a module there?
        Set(a, 0, (uint32_t)L_NO_FILE);
        break;
    default:
        Miss("loader, function " + std::to_string(function));
        Set(a, 0, (uint32_t)L_LINK);
    }
}

// --- files ---
bool Side::OnDisk(const std::string& name, fs::path& out) const
{
    const Name n = Split(name);
    if (folder.empty() || !(n.device.empty() || n.device == "host" || n.device == "cdrom"))
        return false;
    std::error_code ec;
    const fs::path root = fs::canonical(folder, ec);
    if (ec)
        return false;
    fs::path at = root;
    for (size_t from = 1; from < n.path.size();)
    {
        const size_t end = std::min(n.path.find('/', from), n.path.size());
        const std::string part = n.path.substr(from, end - from);
        from = end + 1;
        if (part.empty() || part == ".")
            continue;
        if (part == ".." || part.find(':') != std::string::npos)
            return false;
        // The disc knows capital letters only, a PC's disk may tell them apart: take the name as it is, or else the first that differs in that only.
        fs::path found;
        const std::string big = Upper(part);
        for (fs::directory_iterator it(at, ec), none; !ec && it != none; it.increment(ec))
        {
            const std::u8string u = it->path().filename().u8string();
            const std::string s(u.begin(), u.end());
            if (s == part)
            {
                found = it->path();
                break;
            }
            if (Upper(s) == big && (found.empty() || it->path() < found))
                found = it->path();
        }
        if (found.empty())
            return false;
        at = found;
    }
    const fs::path real = fs::canonical(at, ec); // (a link may lead somewhere, but not out of the folder)
    if (ec || std::mismatch(root.begin(), root.end(), real.begin(), real.end()).first != root.end())
        return false;
    out = real;
    return true;
}
bool Side::Whole(const std::string& name, std::vector<uint8_t>& out)
{
    const int32_t f = OpenFile(name, 1, false);
    if (f < 0)
        return false;
    Open& o = files_[f - 3];
    bool ok = o.kind == Open::CARD || o.size <= MOST;
    if (o.kind == Open::DISC)
        out.resize(ok ? (size_t)o.size : 0), ok = ok && ReadDisc(o, out) == 0;
    else if (o.kind == Open::CARD) // read whole, and the card's file closed again: it has only five
    {
        ps2::MemoryCard& c = card[o.port];
        const int32_t size = c.Seek(o.number, 0, 2);
        ok = size >= 0 && (uint32_t)size <= MOST && c.Seek(o.number, 0, 0) == 0;
        if (ok)
            out.resize((size_t)size), ok = c.Read(o.number, out.data(), (uint32_t)size) == size;
        c.Close(o.number);
    }
    else if (ok && o.kind == Open::MEMORY)
        out = o.data;
    else if (ok)
    {
        out.resize((size_t)o.size);
        FILE* const file = (FILE*)o.file.get();
        out.resize(std::fread(out.data(), 1, out.size(), file));
    }
    o = {};
    return ok;
}
int32_t Side::OpenFile(const std::string& name, uint32_t flags, bool as_folder)
{
    auto slot = std::find_if(files_.begin(), files_.end(), [](const Open& o) { return o.kind == Open::NONE; });
    if (slot == files_.end())
    {
        if (files_.size() >= 32)
            return E_TOO_MANY;
        files_.emplace_back();
        slot = files_.end() - 1;
    }
    const int32_t number = (int32_t)(slot - files_.begin()) + 3; // (0 to 2 are the console's text)
    const Name n = Split(name);
    Open o;
    if (n.device == "mc" && n.number < 2)
    {
        ps2::MemoryCard& c = card[n.number];
        o.port = n.number;
        if (as_folder)
        {
            const int32_t v = c.List(n.path + "/*", false, 32768, o.entries);
            if (v < 0)
                return FromCard(v);
            o.kind = Open::FOLDER;
        }
        else
        {
            ps2::MemoryCard::Entry e;
            if ((flags & 0xA00) == 0xA00 && c.Info(n.path, e) == 0)
                return -17; // it was to be a new one
            o.number = c.Open(n.path, flags & 0x603);
            if (o.number < 0)
                return FromCard(o.number);
            if (flags & 0x100)
                c.Seek(o.number, 0, 2);
            o.kind = Open::CARD;
        }
    }
    else if (n.device == "rom")
    {
        // The version text: programs take the region from its fifth letter. Our own words, in the console's form.
        if (n.path != "/ROMVER")
            return Miss("file " + name), E_NO_ENTRY;
        const std::string text = std::string("0200") + region + "C20261223\n";
        o.data.assign(text.begin(), text.end());
        o.data.resize(16);
        o.size = 16, o.kind = Open::MEMORY;
    }
    else
    {
        if (flags & (2 | 0x600))
            return E_READ_ONLY;
        fs::path p;
        if (OnDisc(n.device))
        {
            DiscFile f;
            if (const int32_t v = FindOnDisc(n.path, f); v < 0)
                return v;
            if (f.folder != as_folder)
                return as_folder ? -20 : -21;
            if (as_folder)
            {
                std::vector<DiscFile> list;
                if (!DiscFiles_List(*disc, f, list))
                    return E_IO;
                for (const DiscFile& x : list)
                {
                    ps2::MemoryCard::Entry& e = o.entries.emplace_back();
                    e.name = x.name, e.mode = x.folder ? 0x25 : 0x15, e.length = x.folder ? 0 : x.size;
                }
                o.kind = Open::FOLDER;
            }
            else if (!f.whole)
                return Miss("a file that lies on the disc in several pieces: " + name), E_IO;
            else
                o.sector = f.sector, o.size = f.size, o.kind = Open::DISC;
            *slot = std::move(o);
            return number;
        }
        if (!n.device.empty() && n.device != "host" && n.device != "cdrom")
            return Miss("device " + n.device), E_NO_DEVICE;
        if (!OnDisk(name, p))
            return E_NO_ENTRY;
        std::error_code ec;
        const bool is_folder = fs::is_directory(p, ec);
        if (is_folder != as_folder)
            return as_folder ? -20 : -21;
        if (as_folder)
        {
            for (fs::directory_iterator it(p, ec), none; !ec && it != none && o.entries.size() < 32768; it.increment(ec))
            {
                ps2::MemoryCard::Entry e;
                std::error_code no;
                const std::u8string u = it->path().filename().u8string();
                e.name.assign(u.begin(), u.end());
                e.mode = it->is_directory(no) ? 0x25 : 0x15;
                e.length = e.mode & 0x20 ? 0 : (uint32_t)std::min<uintmax_t>(it->file_size(no), UINT32_MAX);
                o.entries.push_back(std::move(e));
            }
            std::sort(o.entries.begin(), o.entries.end(), [](const auto& x, const auto& y) { return x.name < y.name; }); // (every system lists them differently)
            o.kind = Open::FOLDER;
        }
        else
        {
#if defined(_WIN32)
            FILE* const f = _wfopen(p.c_str(), L"rb");
#else
            FILE* const f = std::fopen(p.c_str(), "rb");
#endif
            if (!f)
                return E_ACCESS;
            o.file = std::shared_ptr<void>(f, [](void* q) { std::fclose((FILE*)q); });
            o.size = fs::file_size(p, ec), o.kind = Open::DISK;
        }
    }
    *slot = std::move(o);
    return number;
}
int32_t Side::ReadFile(int32_t file, uint32_t to, uint32_t size)
{
    if (file < 3 || file - 3 >= (int32_t)files_.size())
        return file == 0 ? 0 : E_BAD_FILE;
    Open& o = files_[file - 3];
    if (size > MOST)
        return E_INVALID;
    std::vector<uint8_t> d;
    if (o.kind == Open::CARD)
    {
        d.resize(std::min(size, 8u << 20));
        const int32_t v = card[o.port].Read(o.number, d.data(), (uint32_t)d.size());
        if (v < 0)
            return FromCard(v);
        d.resize((size_t)v);
    }
    else if (o.kind == Open::DISK || o.kind == Open::DISC || o.kind == Open::MEMORY)
    {
        d.resize((size_t)std::min<uint64_t>(size, o.at < o.size ? o.size - o.at : 0));
        if (o.kind == Open::DISC)
        {
            if (const int32_t v = ReadDisc(o, d); v < 0)
                return v;
        }
        else if (o.kind == Open::MEMORY)
            std::copy_n(o.data.begin() + (ptrdiff_t)std::min(o.at, o.size), d.size(), d.begin());
        else if (!d.empty())
        {
            FILE* const f = (FILE*)o.file.get();
#if defined(_WIN32)
            _fseeki64(f, (int64_t)o.at, SEEK_SET);
#else
            fseeko(f, (off_t)o.at, SEEK_SET);
#endif
            d.resize(std::fread(d.data(), 1, d.size(), f));
        }
        o.at += d.size();
    }
    else
        return E_BAD_FILE;
    if (!d.empty() && !(write_main && write_main(to, d.data(), (uint32_t)d.size())))
        return E_INVALID;
    return (int32_t)d.size();
}
int32_t Side::WriteFile(int32_t file, const std::vector<uint8_t>& data)
{
    if (file == 1 || file == 2)
    {
        if (print)
            print(std::string_view((const char*)data.data(), data.size()));
        return (int32_t)data.size();
    }
    if (file < 3 || file - 3 >= (int32_t)files_.size() || files_[file - 3].kind != Open::CARD)
        return E_BAD_FILE;
    const Open& o = files_[file - 3];
    return FromCard(card[o.port].Write(o.number, data.data(), (uint32_t)data.size()));
}
int32_t Side::Stat(const std::string& name, uint8_t* out)
{
    const Name n = Split(name);
    ps2::MemoryCard::Entry e;
    if (n.device == "mc" && n.number < 2)
    {
        if (const int32_t v = card[n.number].Info(n.path, e); v < 0)
            return FromCard(v);
    }
    else
    {
        fs::path p;
        std::error_code ec;
        DiscFile f;
        if (OnDisc(n.device) ? FindOnDisc(n.path, f) != 0 : !OnDisk(name, p))
            return E_NO_ENTRY;
        const bool is_folder = p.empty() ? f.folder : fs::is_directory(p, ec);
        e.mode = is_folder ? 0x25 : 0x15;
        e.length = is_folder ? 0 : p.empty() ? f.size : (uint32_t)std::min<uintmax_t>(fs::file_size(p, ec), UINT32_MAX);
    }
    const uint32_t mode = e.mode;
    std::memset(out, 0, 40);
    std::memcpy(out, &mode, 4), std::memcpy(out + 4, &e.attr, 4), std::memcpy(out + 8, &e.length, 4);
    std::memcpy(out + 12, e.created.data(), 8), std::memcpy(out + 20, e.modified.data(), 8), std::memcpy(out + 28, e.modified.data(), 8);
    return 0;
}
void Side::Files(uint32_t function, Args& a, uint32_t sent)
{
    int32_t v = E_INVALID;
    const int32_t file = (int32_t)U(a, 0);
    const bool ours = file >= 3 && file - 3 < (int32_t)files_.size() && files_[file - 3].kind != Open::NONE;
    const auto on_card = [&](const std::string& name) { const Name n = Split(name); return n.device == "mc" && n.number < 2 ? &card[n.number] : nullptr; };
    const auto name_at = [&](uint32_t at) { return Text(a, at, std::min(256u, sent > at ? sent - at : 0)); };
    switch (function)
    {
    case 0:
        v = OpenFile(name_at(4), U(a, 0), U(a, 0) & O_FOLDER);
        break;
    case 1: case 10: // close a file, a folder
        v = file >= 0 && file < 3 ? 0 : E_BAD_FILE;
        if (ours)
        {
            Open& o = files_[file - 3];
            v = o.kind == Open::CARD ? FromCard(card[o.port].Close(o.number)) : 0;
            o = {};
        }
        break;
    case 2: // read(file, to, size, where the ends that don't lie on a group of 16 bytes go: nowhere, everything is written at once)
    {
        const uint32_t none[2]{}, ends = U(a, 3);
        v = ReadFile(file, U(a, 1), U(a, 2));
        if (ends && write_main)
            write_main(ends, none, 8);
        break;
    }
    case 3: // write(file, from, size, how many of the first bytes came along)
    {
        const uint32_t size = U(a, 2), early = std::min({U(a, 3), 16u, size});
        if (size > MOST)
            break;
        std::vector<uint8_t> d(a.begin() + 16, a.begin() + 16 + early), rest = FromMain(U(a, 1) + early, size - early);
        if (rest.size() != size - early)
            break;
        d.insert(d.end(), rest.begin(), rest.end());
        v = WriteFile(file, d);
        break;
    }
    case 4: // seek(file, offset, from)
        v = E_BAD_FILE;
        if (ours && files_[file - 3].kind != Open::FOLDER)
        {
            Open& o = files_[file - 3];
            const uint32_t from = U(a, 2);
            if (o.kind == Open::CARD)
                v = FromCard(card[o.port].Seek(o.number, (int32_t)U(a, 1), from));
            else if (const int64_t to = (from == 0 ? 0 : from == 1 ? (int64_t)o.at : (int64_t)o.size) + (int32_t)U(a, 1); from > 2 || to < 0 || to > INT32_MAX)
                v = E_INVALID;
            else
                o.at = (uint64_t)to, v = (int32_t)to;
        }
        break;
    case 6: case 8: case 7: // remove, remove a folder, make one
    {
        ps2::MemoryCard* const c = on_card(name_at(0));
        const std::string path = Split(name_at(0)).path;
        v = !c ? E_READ_ONLY : FromCard(function == 7 ? c->Open(path, ps2::MemoryCard::NEW_FOLDER) : c->Delete(path));
        break;
    }
    case 9:
        v = OpenFile(name_at(0), 1, true);
        break;
    case 11: // the next one in a folder: 1, at the end 0
        v = E_BAD_FILE;
        if (ours && files_[file - 3].kind == Open::FOLDER)
        {
            Open& o = files_[file - 3];
            v = 0;
            if (o.at < o.entries.size())
            {
                const ps2::MemoryCard::Entry& e = o.entries[(size_t)o.at++];
                uint8_t d[300]{};
                const uint32_t mode = e.mode;
                std::memcpy(d, &mode, 4), std::memcpy(d + 4, &e.attr, 4), std::memcpy(d + 8, &e.length, 4);
                std::memcpy(d + 12, e.created.data(), 8), std::memcpy(d + 20, e.modified.data(), 8), std::memcpy(d + 28, e.modified.data(), 8);
                std::memcpy(d + 40, e.name.data(), std::min<size_t>(e.name.size(), 255));
                v = write_main && write_main(U(a, 1), d, sizeof d) ? 1 : E_INVALID;
            }
        }
        break;
    case 12: // what is there about a name
    {
        uint8_t d[40];
        const uint32_t to = U(a, 0);
        v = Stat(name_at(4), d);
        if (v == 0 && !(write_main && write_main(to, d, sizeof d)))
            v = E_INVALID;
        break;
    }
    case 14:
    {
        ps2::MemoryCard* const c = on_card(name_at(0));
        v = c ? FromCard(c->Format()) : E_NO_DEVICE;
        break;
    }
    default:
        Miss("files, function " + std::to_string(function));
    }
    Set(a, 0, (uint32_t)v);
}

// --- pads ---
// Both kinds of the pad service take one order each time, in the first word; the answer's place depends on the order.
void Side::Pads(Args& a)
{
    const uint32_t order = U(a, 0), port = U(a, 1), slot = U(a, 2);
    const bool ok = port < 2 && slot == 0;
    PadPort none, &p = ok ? pads_[port] : none;
    const auto answer = [&](uint32_t word, uint32_t v) { Set(a, word, v); };
    switch (order)
    {
    case 0x10: // begin: a buffer that tells which ports are in use
        pad_lines_ = U(a, 4);
        answer(3, 1);
        break;
    case 0x12:
        answer(3, 0x400);
        break;
    case 1: case 0x80000100: // open(port, slot, the program's buffer)
    {
        const uint32_t area = U(a, 4);
        uint8_t first = 0;
        p = {};
        p.old = order != 1;
        // Two halves; the old kind is 64 or 128 bytes long, and the program has filled the buttons of both with ones.
        p.step = p.old && read_main && read_main(area + 0x48, &first, 1) && first == 0xFF ? 64 : 128;
        p.area = ok ? area : 0;
        answer(3, ok), answer(5, 0x4000);
        break;
    }
    case 0x0E: case 0x8000010D: // close
        p = {};
        answer(3, 1);
        break;
    case 0x0F: case 0x8000010E: // end
        pads_[0] = pads_[1] = {}, pad_lines_ = 0;
        answer(3, 1);
        break;
    case 0x0C: case 0x8000010B:
        answer(3, 2);
        break;
    case 0x0D: case 0x8000010C:
        answer(3, 1);
        break;
    case 6: case 0x80000105: // with sticks (1) or without (0); 3: the player may not change it
        p.analog = U(a, 3) == 1, p.pressure = p.pressure && p.analog, p.locked = U(a, 4) == 3;
        answer(5, ok);
        break;
    case 7: case 0x80000106: // the motors' bytes now
        std::memcpy(p.direct, &a[12], 6);
        if (ok)
            Rumble((int)port);
        answer(5, ok);
        break;
    case 8: case 0x80000107: // which of these bytes is which motor
        std::memcpy(p.align, &a[12], 6);
        answer(5, ok);
        break;
    case 9: case 0x80000108: // which buttons and sticks it can report
        answer(3, ok ? 0x3FFFF : 0);
        break;
    case 0x0A: case 0x80000109: // report how hard they are pressed, or not
        p.pressure = U(a, 3) == 0xFFF, p.analog = p.analog || p.pressure;
        answer(4, ok);
        break;
    case 0x80000102: // motor so-and-so, property so-and-so
    {
        constexpr uint8_t motors[2][4] = {{1, 2, 0, 0x0A}, {1, 1, 1, 0x14}};
        const uint32_t motor = U(a, 3), what = U(a, 4) - 1;
        answer(5, motor == ~0u ? 2 : motor < 2 && what < 4 ? motors[motor][what] : 0);
        break;
    }
    case 0x80000104: // kinds of reports: the one now, its number, a table of all
    {
        const uint32_t what = U(a, 3), index = U(a, 4);
        answer(5, what == 1 || what == 2 ? (p.analog ? 7 : 4) : what == 3 ? p.analog : what == 4 ? (index == ~0u ? 2 : index == 0 ? 4 : index == 1 ? 7 : 0) : 0);
        break;
    }
    default:
        Miss("pads, order " + Hex(order));
    }
}
void Side::Rumble(int port)
{
    const PadPort& p = pads_[port];
    bool small = false;
    uint8_t big = 0;
    for (int n = 0; n < 6; n++)
        if (p.align[n] == 0)
            small = p.direct[n] & 1;
        else if (p.align[n] == 1)
            big = p.direct[n];
    if (rumble)
        rumble(port, small, big);
}
void Side::WritePad(int port, const Pad& now)
{
    PadPort& p = pads_[port];
    uint8_t data[32]{};
    const uint8_t kind = p.pressure ? 0x79 : p.analog ? 0x73 : 0x41;
    const uint16_t up = (uint16_t)~now.buttons;
    data[1] = kind, data[2] = (uint8_t)up, data[3] = (uint8_t)(up >> 8);
    std::memcpy(data + 4, p.analog ? now.sticks : Pad{}.sticks, 4);
    if (p.pressure)
    {
        constexpr uint16_t order[12] = {B_RIGHT, B_LEFT, B_UP, B_DOWN, B_TRIANGLE, B_CIRCLE, B_CROSS, B_SQUARE, B_L1, B_R1, B_L2, B_R2};
        for (int n = 0; n < 12; n++)
            data[8 + n] = !(now.buttons & order[n]) ? 0 : now.pressure[n] ? now.pressure[n] : 0xFF;
    }
    const uint8_t state = now.there ? 6 : 0; // "stable", "nothing there"
    const uint32_t frame = ++p.frame, length = now.there ? 32 : 0;
    uint8_t out[128]{};
    if (p.old)
    {
        std::memcpy(out, &frame, 4);
        out[4] = state, out[6] = now.there;
        std::memcpy(out + 8, data, 32), std::memcpy(out + 40, &length, 4);
        out[45] = 2, out[46] = 3; // can be set up; a DualShock 2
    }
    else
    {
        constexpr uint8_t motors[8] = {1, 2, 0, 0x0A, 1, 1, 1, 0x14};
        constexpr uint16_t kinds[4] = {4, 7, 0, 0};
        std::memcpy(out, data, 32);
        std::memcpy(out + 32, p.direct, 6), std::memcpy(out + 40, p.align, 6), std::memcpy(out + 48, motors, 8), std::memcpy(out + 80, kinds, 8);
        std::memcpy(out + 88, &frame, 4), std::memcpy(out + 96, &length, 4);
        if (now.there)
            out[100] = 2, out[101] = kind, out[102] = 3, out[103] = 1, out[104] = 2, out[105] = p.analog, out[106] = 2, out[109] = p.analog, out[110] = p.locked, out[111] = 6, out[114] = 1;
        out[112] = state;
    }
    if (!(write_main && write_main(p.area + (frame & 1) * p.step, out, p.step)))
        p.area = 0;
}
void Side::HalfPicture()
{
    for (int port = 0; port < 2; port++)
        if (pads_[port].area)
            WritePad(port, pad ? pad(port) : Pad{});
    if (pad_lines_ && write_main)
    {
        const uint32_t lines[3] = {++pad_frame_, pads_[0].area ? 1u : 0u, pads_[1].area ? 1u : 0u};
        write_main(pad_lines_ + (pad_frame_ & 1) * 128, lines, sizeof lines);
    }
    for (ps2::MemoryCard& c : card)
        c.HalfPicture();
    Sound();
}

// --- sound: the blocks that are due by now (console time: half pictures times their cycles), and the calls that waited for them ---
void Side::Sound()
{
    fields_++;
    const int64_t due = fields_ * field_cycles / (Audsrv::BLOCK * Audsrv::SAMPLE_CYCLES);
    int16_t block[Audsrv::BLOCK * 2];
    for (; blocks_ < due; blocks_++)
    {
        audsrv_.Block(block);
        if (sound)
            sound(block, Audsrv::BLOCK);
        if (audsrv_.WantsCallback())
            Miss("audsrv: a call back to the main processor (on_fillbuf)");
        // Asked (again) in order; one that still can't be answered keeps the later ones to its service waiting.
        std::vector<uint32_t> still;
        for (auto c = waiting_.begin(); c != waiting_.end();)
        {
            if (std::find(still.begin(), still.end(), c->service) == still.end())
            {
                wait_ = false;
                if (!Call(c->service, c->w[8], c->a, std::min(c->w[9], CALL_SIZE)))
                    Miss("function " + Hex(c->w[8]) + " of service " + Hex(c->service));
                if (!wait_)
                {
                    Finish(c->w, c->a);
                    c = waiting_.erase(c);
                    continue;
                }
                still.push_back(c->service);
            }
            ++c;
        }
        wait_ = false;
    }
}
void Side::Finish(const uint32_t* w, Args& a)
{
    const uint32_t size = std::min(w[11], CALL_SIZE);
    if (size && write_main)
        write_main(w[10], a.data(), size);
    if (w[12])
        Send(0x80000008, {w[4], w[5], w[6], w[7], w[2]});
    else if (const uint32_t zero = 0; write_main) // only the packet is given back
        write_main(w[5] + 16, &zero, 4), write_main(w[5] + 24, &zero, 4);
}

// --- memory cards ---
void Side::Cards(uint32_t function, Args& a)
{
    using Card = ps2::MemoryCard;
    // The older module numbers its functions differently from the newer; both are here, whichever was loaded has its own.
    const bool newer = std::find(loaded_.begin(), loaded_.end(), "XMCSERV") != loaded_.end(), older = std::find(loaded_.begin(), loaded_.end(), "MCSERV") != loaded_.end();
    enum Order { NONE, BEGIN, INFO, OPEN, CLOSE, SEEK, READ, WRITE, FLUSH, CHDIR, LIST, SETINFO, REMOVE, FORMAT, UNFORMAT, ROOM, PRIORITY, PAGES };
    constexpr struct { uint8_t newer, older; Order order; } orders[] = {
        {0xFE, 0x70, BEGIN}, {0x01, 0x78, INFO}, {0x02, 0x71, OPEN}, {0x03, 0x72, CLOSE}, {0x04, 0x75, SEEK}, {0x05, 0x73, READ}, {0x06, 0x74, WRITE}, {0x0A, 0x7A, FLUSH},
        {0x0C, 0x7B, CHDIR}, {0x0D, 0x76, LIST}, {0x0E, 0x7C, SETINFO}, {0x0F, 0x79, REMOVE}, {0x10, 0x77, FORMAT}, {0x11, 0x80, UNFORMAT}, {0x12, 0, ROOM}, {0x14, 0, PRIORITY},
        {0x33, 0x7D, PAGES}, {0, 0x7E, PAGES}, {0, 0x7F, PAGES}};
    Order order = NONE;
    bool is_newer = false;
    for (const auto& o : orders)
        if (function && ((newer && function == o.newer) || (older && function == o.older)))
            order = o.order, is_newer = newer && function == o.newer;
    int32_t& v = card_answer_;
    const auto finish = [&] { Set(a, 0, (uint32_t)v); };
    // Two forms of what is sent: with a number of a file, or with a name.
    const uint32_t w[8] = {U(a, 0), U(a, 1), U(a, 2), U(a, 3), U(a, 4), U(a, 5), U(a, 6), U(a, 7)};
    const bool named = order == OPEN || order == CHDIR || order == LIST || order == SETINFO || order == REMOVE || order == ROOM;
    const uint32_t port = named ? w[0] : w[1];
    const std::string name = named ? Text(a, 20, 1024) : "";
    const int32_t file = (int32_t)w[0];
    // A file's number holds its card.
    Card* const by_file = file >= 0 && file < 2 * Card::MAX_FILES ? &card[file / Card::MAX_FILES] : nullptr;
    const int32_t inside = file % Card::MAX_FILES;
    const bool needs_file = order == CLOSE || order == SEEK || order == READ || order == WRITE || order == FLUSH;
    if (order == NONE || order == PAGES)
    {
        Miss("memory cards, function " + Hex(function));
        return finish(); // (PS2SDK finds out which module is there by the answer that doesn't change)
    }
    if (order == BEGIN)
    {
        v = 0;
        if (is_newer)
            Set(a, 1, 0x20A), Set(a, 2, 0x20E); // the modules' versions: new enough for every library
        return finish();
    }
    if (needs_file ? !by_file : port >= 2)
        return v = needs_file ? (int32_t)Card::DENIED : -1, finish();
    Card& c = needs_file ? *by_file : card[port];
    switch (order)
    {
    case INFO: // what kind of card, how much room, formatted?
    {
        const bool want_kind = is_newer ? w[5] : w[3], want_room = w[4], want_format = is_newer && w[3];
        const uint32_t kind = c.Present() ? 2 : 0, room = c.Free(), formatted = c.Formatted();
        if (write_main && want_kind)
            write_main(w[7], &kind, 4);
        if (write_main && want_room)
            write_main(w[7] + 4, &room, 4);
        if (write_main && want_format)
            write_main(w[7] + 144, &formatted, 4);
        v = !c.Present() ? Card::NO_CARD : !c.Formatted() ? Card::NO_FORMAT : card_seen_[port] ? 0 : -1; // -1: another card than before
        card_seen_[port] = c.Formatted();
        break;
    }
    case OPEN:
        v = c.Open(name, w[2]);
        if (v >= 0 && !(w[2] & Card::NEW_FOLDER))
            v += (int32_t)port * Card::MAX_FILES;
        break;
    case CLOSE: v = c.Close(inside); break;
    case SEEK: v = c.Seek(inside, (int32_t)w[4], w[5]); break;
    case FLUSH: v = c.Flush(inside); break;
    case READ:
    {
        const uint32_t none[2]{};
        std::vector<uint8_t> d(std::min(w[3], 8u << 20));
        v = c.Read(inside, d.data(), (uint32_t)d.size());
        if (v > 0 && !(write_main && write_main(w[6], d.data(), (uint32_t)v)))
            v = Card::DENIED;
        if (write_main && w[7])
            write_main(w[7], none, 8); // no ends to be put in place
        break;
    }
    case WRITE: // w[5] bytes came along, the rest lies in the program's memory
    {
        const uint32_t early = std::min(w[5], 16u);
        std::vector<uint8_t> d(a.begin() + 32, a.begin() + 32 + early), rest = FromMain(w[6], w[3]);
        if (rest.size() != w[3])
        {
            v = Card::DENIED;
            break;
        }
        d.insert(d.end(), rest.begin(), rest.end());
        v = c.Write(inside, d.data(), (uint32_t)d.size());
        break;
    }
    case CHDIR:
    {
        const std::string was = c.Folder();
        if (w[4] && write_main)
            write_main(w[4], was.c_str(), (uint32_t)was.size() + 1);
        v = c.ChangeFolder(name);
        break;
    }
    case LIST:
    {
        std::vector<Card::Entry> found;
        v = c.List(name, w[2] != 0, std::min(w[3], 32768u), found);
        for (size_t n = 0; n < found.size(); n++)
        {
            const Card::Entry& e = found[n];
            uint8_t d[64]{};
            std::memcpy(d, e.created.data(), 8), std::memcpy(d + 8, e.modified.data(), 8);
            std::memcpy(d + 16, &e.length, 4), std::memcpy(d + 20, &e.mode, 2), std::memcpy(d + 28, &e.attr, 4);
            std::memcpy(d + 32, e.name.data(), std::min<size_t>(e.name.size(), 31));
            if (!(write_main && write_main(w[4] + (uint32_t)n * 64, d, 64)))
                v = Card::DENIED;
        }
        break;
    }
    case SETINFO:
    {
        const std::vector<uint8_t> d = FromMain(w[4], 64);
        Card::Entry e;
        if (d.empty())
        {
            v = Card::DENIED;
            break;
        }
        std::copy_n(d.begin(), 8, e.created.begin()), std::copy_n(d.begin() + 8, 8, e.modified.begin());
        std::memcpy(&e.mode, &d[20], 2), std::memcpy(&e.attr, &d[28], 4);
        e.name = Text(d, 32, 32);
        v = c.SetInfo(name, w[2], e);
        break;
    }
    case REMOVE: v = c.Delete(name); break;
    case FORMAT: v = c.Format(); break;
    case UNFORMAT: v = c.Unformat(); break;
    case ROOM: v = c.FreeEntries(name); break;
    default: v = 0;
    }
    finish();
}
} // namespace iop
