// SPDX-License-Identifier: GPL-3.0-or-later
// Xbox / Xbox 360 game discs for the installer (xbox_disc.h). Format notes:
//   XDVDFS (the game partition): sectors of 2048 bytes. Sector 32 of the partition is the
//   volume descriptor: "MICROSOFT*XBOX*MEDIA" (20 bytes), the root directory's sector and
//   size (little-endian u32 each), a timestamp, and the magic again at its end (0x7EC).
//   A directory is a binary search tree of entries, each: left and right child offsets
//   (u16, in 4-byte units from the directory's start; 0 = none), the data's sector and
//   size (u32), attributes (u8, 0x10 = directory), the name's length (u8) and the name.
//   0xFFFF/0xFFFF marks padding (an empty directory). Every number is little-endian.
//   XEX2 (360 executables): big-endian. "XEX2", then at 0x14 the count of optional headers
//   and from 0x18 their (key, value) pairs. Key 0x00040006 is the execution info; its value
//   is the offset of a struct with the title ID at +0x0C.
//   XBE (Xbox executables): "XBEH", the image's load address at 0x104 and the certificate's
//   address at 0x118 (little-endian); the title ID is at certificate + 0x08.
#include "xbox_disc.h"
#include "file_names.h"
#include "game_file.h"
#include "install.h"
#include "room.h"
#include "xex_plain.h"
#include "../platform/utf8_path.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

namespace fs = std::filesystem;

namespace
{
constexpr uint64_t kSector = 2048;
constexpr char kMagic[] = "MICROSOFT*XBOX*MEDIA";   // 20 characters
// where the game partition starts in a full disc dump (and 0: an XISO, the partition alone)
constexpr uint64_t kPartitionOffsets[] = { 0, 0x0FD90000, 0x02080000, 0x18300000, 0x0FDA0000 };

struct FileCloser { void operator()(FILE* f) const { fclose(f); } };
using File = std::unique_ptr<FILE, FileCloser>;

File Open(const fs::path& p, const wchar_t* mode) { return File(_wfopen(p.c_str(), mode)); }

bool ReadAt(FILE* f, uint64_t off, void* out, size_t len)
{
    return _fseeki64(f, (int64_t)off, SEEK_SET) == 0 && fread(out, 1, len, f) == len;
}

uint16_t Le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t Le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
uint32_t Be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

bool IsExecutableName(const fs::path& p)
{
    std::string n = PathShown(p.filename());   // (not string(): see IsGameFile, ui/library.cpp)
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return (char)tolower(c); });
    return n == "default.xex" || n == "default.xbe";
}

// ---------------------------------------------------------------- XDVDFS
struct Entry
{
    std::string path;   // relative, '/'-separated
    uint32_t sector;
    uint32_t size;
    bool dir;
};

struct Volume
{
    File f;
    uint64_t base = 0;   // byte offset of the game partition in the image
    uint32_t rootSector = 0, rootSize = 0;
    uint64_t listed = 0;   // bytes of directories read for one list (ListDir)
};

// the game partition's volume descriptor at one of the known offsets
bool OpenVolume(const fs::path& image, Volume& v)
{
    v.f = File(GameFile_Open(image));   // (also a file the Android app hands over: game_file.h)
    if (!v.f) return false;
    uint8_t vd[kSector];
    for (uint64_t base : kPartitionOffsets)
    {
        if (!ReadAt(v.f.get(), base + 32 * kSector, vd, sizeof(vd))) continue;
        if (memcmp(vd, kMagic, 20) != 0 || memcmp(vd + 0x7EC, kMagic, 20) != 0) continue;
        v.base = base;
        v.rootSector = Le32(vd + 20);
        v.rootSize = Le32(vd + 24);
        return true;
    }
    return false;
}

// The most entries a disc's directories may list together. Real discs have some thousands. (A
// damaged image can name one directory from many places: the same few entries, listed again for
// each of them and for each level below, never come to an end.)
constexpr size_t kMaxEntries = 500000;
// ... and the most bytes: an entry can also name a large directory that has nothing in it, which adds no entry
constexpr uint64_t kMaxListed = 64ull << 20;

// Every entry of one directory, in tree order, and with recurse those of its subdirectories.
// above: the sectors of the directories this one is in (one that holds itself is damaged).
bool ListDir(Volume& v, uint32_t sector, uint32_t size, const std::string& prefix, std::vector<Entry>& out,
             std::vector<uint32_t>& above, bool recurse, std::string& error)
{
    if (size == 0) return true;   // empty directory
    if (above.size() > 64 || (v.listed += size) > kMaxListed || std::find(above.begin(), above.end(), sector) != above.end())
    {
        error = "the disc's directory tree is damaged";
        return false;
    }
    above.push_back(sector);
    std::vector<uint8_t> d(size);
    if (!ReadAt(v.f.get(), v.base + sector * kSector, d.data(), size))
    {
        error = "cannot read a directory of the disc (image cut short?)";
        return false;
    }
    // walk the tree from its root entry (offset 0); every entry is visited once
    std::vector<uint32_t> todo = { 0 };
    std::vector<bool> seen(size / 4 + 1);
    while (!todo.empty())
    {
        uint32_t off = todo.back();
        todo.pop_back();
        if (off + 14 > size || seen[off / 4]) continue;
        seen[off / 4] = true;
        const uint8_t* e = d.data() + off;
        uint16_t left = Le16(e), right = Le16(e + 2);
        if (left == 0xFFFF && right == 0xFFFF) continue;   // padding
        uint8_t nameLen = e[13];
        if (off + 14 + nameLen > size)
        {
            error = "the disc's directory tree is damaged";
            return false;
        }
        std::string name((const char*)e + 14, nameLen);
#if defined(_WIN32) || defined(__APPLE__)
        // The disc has bytes, Windows wants text: a name that isn't UTF-8 (Western European letters
        // in one byte each, or damage) can't become a path as it is, and trying to throws. A Mac's disk
        // refuses such a name ("illegal byte sequence"), so it gets the same letters there. Done before
        // the check below, which must see the name the file will have. (On Linux a file name is bytes.)
        name = Utf8_FromForeign(name);
#endif
        if (!FileName_IsPlain(name))   // (one plain name: file_names.h)
        {
            error = "the disc has an invalid file name";
            return false;
        }
        Entry ent{ prefix + name, Le32(e + 4), Le32(e + 8), (e[12] & 0x10) != 0 };
        if (out.size() >= kMaxEntries)
        {
            error = "the disc's directory tree is damaged (too many entries)";
            return false;
        }
        out.push_back(ent);
        if (recurse && ent.dir && !ListDir(v, ent.sector, ent.size, ent.path + "/", out, above, true, error)) return false;
        if (right) todo.push_back(right * 4u);
        if (left) todo.push_back(left * 4u);
    }
    above.pop_back();
    return true;
}

bool ListVolume(Volume& v, bool recurse, std::vector<Entry>& out, std::string& error)
{
    std::vector<uint32_t> above;
    v.listed = 0;
    return ListDir(v, v.rootSector, v.rootSize, "", out, above, recurse, error);
}

// ---------------------------------------------------------------- executables
bool TitleFromExecutable(const std::vector<uint8_t>& h, XboxTitle& out, std::string& error)
{
    if (h.size() >= 0x18 && memcmp(h.data(), "XEX2", 4) == 0)
    {
        uint32_t count = Be32(h.data() + 0x14);
        for (uint32_t i = 0; i < count && 0x18 + i * 8 + 8 <= h.size(); i++)
        {
            const uint8_t* kv = h.data() + 0x18 + i * 8;
            if (Be32(kv) != 0x00040006) continue;   // execution info
            const size_t off = Be32(kv + 4);   // (size_t: in 32 bits a huge offset + 0x10 wraps and passes)
            if (off + 0x10 > h.size()) break;
            out.console = XboxConsole::Xbox360;
            out.titleId = Be32(h.data() + off + 0x0C);
            out.encrypted = Xex_IsEncrypted(h.data(), h.size());
            return true;
        }
        error = "default.xex has no execution info (title ID)";
        return false;
    }
    if (h.size() >= 0x11C && memcmp(h.data(), "XBEH", 4) == 0)
    {
        const size_t base = Le32(h.data() + 0x104), cert = Le32(h.data() + 0x118);   // (size_t: as above)
        if (cert < base || cert - base + 0x0C > h.size())
        {
            error = "default.xbe has no certificate (title ID)";
            return false;
        }
        out.console = XboxConsole::Xbox;
        out.titleId = Le32(h.data() + (cert - base) + 0x08);
        return true;
    }
    error = "the game's executable is not a XEX2 or XBE file";
    return false;
}

constexpr size_t kHeaderRead = 1 << 20;   // the headers are at the start of the file

// default.xex, else default.xbe, in the disc's root directory
const Entry* FindExecutable(const std::vector<Entry>& entries)
{
    for (const char* want : { "default.xex", "default.xbe" })
        for (auto& e : entries)
            if (!e.dir && _stricmp(e.path.c_str(), want) == 0) return &e;
    return nullptr;
}

bool WriteChunked(FILE* in, uint64_t off, uint64_t size, const fs::path& to, std::vector<uint8_t>& buf,
                  InstallProgress& progress, std::string& error, bool& canceled)
{
    File out = Open(to, L"wb");
    if (!out)
    {
        error = "cannot write " + PathShown(to);
        return false;
    }
    if (_fseeki64(in, (int64_t)off, SEEK_SET) != 0)
    {
        error = "cannot read the image";
        return false;
    }
    while (size)
    {
        size_t n = (size_t)std::min<uint64_t>(size, buf.size());
        if (fread(buf.data(), 1, n, in) != n)
        {
            error = "cannot read " + PathShown(to.filename()) + " from the image (image cut short?)";
            return false;
        }
        if (fwrite(buf.data(), 1, n, out.get()) != n)
        {
            error = "cannot write " + PathShown(to) + " (disk full?)";
            return false;
        }
        size -= n;
        progress.done += n;
        if (progress.cancel)
        {
            canceled = true;
            return false;
        }
    }
    if (fclose(out.release()) != 0)
    {
        error = "cannot write " + PathShown(to) + " (disk full?)";
        return false;
    }
    return true;
}
}   // namespace

std::string XboxDisc_TitleHex(uint32_t titleId)
{
    char s[9];
    snprintf(s, sizeof(s), "%08X", titleId);
    return s;
}

bool XboxDisc_Is(const fs::path& image)
{
    if (IsExecutableName(image)) return true;
    Volume v;
    return OpenVolume(image, v);
}

bool XboxDisc_ReadTitle(const fs::path& image, XboxTitle& out, std::string& error)
{
    std::vector<uint8_t> h;
    if (IsExecutableName(image))
    {
        // a game folder: the executable itself
        File f = Open(image, L"rb");
        if (!f)
        {
            error = "cannot open " + PathShown(image);
            return false;
        }
        h.resize(kHeaderRead);
        h.resize(fread(h.data(), 1, h.size(), f.get()));
        return TitleFromExecutable(h, out, error);
    }
    Volume v;
    if (!OpenVolume(image, v))
    {
        error = "not an Xbox or Xbox 360 disc image";
        return false;
    }
    std::vector<Entry> root;
    if (!ListVolume(v, false, root, error)) return false;
    const Entry* exe = FindExecutable(root);
    if (!exe)
    {
        error = "the disc has no default.xex or default.xbe";
        return false;
    }
    h.resize(std::min<size_t>(exe->size, kHeaderRead));
    if (!ReadAt(v.f.get(), v.base + exe->sector * kSector, h.data(), h.size()))
    {
        error = "cannot read " + exe->path + " (image cut short?)";
        return false;
    }
    return TitleFromExecutable(h, out, error);
}

bool XboxDisc_Extract(const fs::path& image, const fs::path& dest, InstallProgress& progress, std::string& error,
                      bool& canceled)
{
    canceled = false;
    std::error_code ec;
    std::vector<uint8_t> buf(1 << 20);
    if (IsExecutableName(image))
    {
        // a game folder: copy everything in it
        fs::path src = image.parent_path();
        std::vector<fs::directory_entry> files;
        uint64_t total = 0;
        for (auto& e : fs::recursive_directory_iterator(src, ec))
            if (e.is_directory(ec))
                fs::create_directories(dest / fs::relative(e.path(), src, ec), ec);   // empty ones too
            else if (e.is_regular_file(ec))
            {
                files.push_back(e);
                total += e.file_size(ec);
            }
        if (ec)
        {
            error = "cannot read the folder " + PathShown(src) + ": " + ec.message();
            return false;
        }
        progress.total = total;
        progress.done = 0;
        for (auto& e : files)
        {
            fs::path to = dest / fs::relative(e.path(), src, ec);
            fs::create_directories(to.parent_path(), ec);
            File in = Open(e.path(), L"rb");
            if (!in)
            {
                error = "cannot read " + PathShown(e.path());
                return false;
            }
            if (!WriteChunked(in.get(), 0, e.file_size(ec), to, buf, progress, error, canceled)) return false;
        }
        return true;
    }

    Volume v;
    if (!OpenVolume(image, v))
    {
        error = "not an Xbox or Xbox 360 disc image";
        return false;
    }
    std::vector<Entry> entries;
    if (!ListVolume(v, true, entries, error)) return false;
    uint64_t total = 0;
    for (auto& e : entries)
        if (!e.dir) total += e.size;
    if (!Install_RoomFor(dest, total, error)) return false;
    progress.total = total;
    progress.done = 0;
    for (auto& e : entries)
    {
        fs::path to = dest / PathFromUtf8(e.path);
        if (e.dir)
        {
            fs::create_directories(to, ec);
            if (ec)
            {
                error = "cannot create " + PathShown(to) + ": " + ec.message();
                return false;
            }
            continue;
        }
        fs::create_directories(to.parent_path(), ec);
        if (!WriteChunked(v.f.get(), v.base + e.sector * kSector, e.size, to, buf, progress, error, canceled)) return false;
    }
    return true;
}
