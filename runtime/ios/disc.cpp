// SPDX-License-Identifier: GPL-2.0-only
#include "disc.h"
#include "../log.h"
#include "../mods/mods.h"
#include "../tas/tas.h"
#include "../hw/hw.h"
#include "../install/file_names.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#elif !defined(__ANDROID__)
#include <iconv.h>
#endif

struct Extent
{
    uint64_t offset;   // byte offset inside the decrypted partition
    uint64_t size;
    std::filesystem::path host;   // empty: the patched FST in memory (s_fst)
    std::string path;             // host file as text (open-file cache key, TAS file conditions)
};

bool g_isGameCube = false;   // hw/hw.h; set by Disc_Open, which knows first

static std::vector<Extent> s_extents;   // sorted by offset
static std::vector<uint8_t> s_fst;      // fst.bin with the mods' files patched in
static std::map<std::string, std::filesystem::path> s_modFiles;   // files/ path, lower case -> mod file
static std::string s_dataDir;
static std::string s_rawPath;   // unencrypted disc area: disc/unencrypted.bin or the ISO
static uint8_t s_header[0x440];
static uint64_t s_partitionOffset = 0;
static std::mutex s_mutex;

// Small cache of open host files
static std::map<std::string, FILE*> s_files;

static FILE* GetFile(const std::string& p, const std::filesystem::path& host)
{
    auto it = s_files.find(p);
    if (it != s_files.end()) return it->second;
    // shared for deletion: the mod browser can replace or remove a loaded mod's files while
    // the game runs (it keeps reading the old ones until it restarts)
    FILE* f = nullptr;
#ifdef _WIN32
    HANDLE h = CreateFileW(host.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE)
    {
        int fd = _open_osfhandle((intptr_t)h, _O_RDONLY | _O_BINARY);
        if (fd < 0) CloseHandle(h);
        else if (!(f = _fdopen(fd, "rb"))) _close(fd);
    }
#else
    f = fopen(host.c_str(), "rb");   // POSIX files can always be replaced or removed while open
#endif
    if (s_files.size() > 64)
    {
        for (auto& kv : s_files) if (kv.second) fclose(kv.second);
        s_files.clear();
    }
    s_files[p] = f;
    return f;
}

static bool ReadWhole(const std::filesystem::path& p, std::vector<uint8_t>& out)
{
    FILE* f = nullptr;
    if (_wfopen_s(&f, p.c_str(), L"rb") || !f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    out.resize(n);
    fread(out.data(), 1, n, f);
    fclose(f);
    return true;
}

static inline uint32_t BE32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

static void AddExtent(uint64_t off, uint64_t size, const std::filesystem::path& host, const std::string& path)
{
    if (size) s_extents.push_back({ off, size, host, path });
}

static void AddExtent(uint64_t off, uint64_t size, const std::string& path)
{
    AddExtent(off, size, std::filesystem::path(path), path);
}

// A file name from fst.bin as UTF-8, the way the installer named the file (nod decodes the
// disc's names as Shift JIS): Japanese discs have names such as Sonic Heroes'
// "\x82\x93\x82\x94\x82\x87" ("stg" in full-width letters). ASCII names are the same either way.
// Before, the raw bytes became a host path through the system's code page, which threw on them
// ("No mapping for the Unicode character exists") and stopped the game at start. Android has
// no Shift JIS decoder: there only full-width letters and digits are decoded, and other bytes
// become "_" (that file then can't be found: a failed read, not a crash).
static std::string FstNameUtf8(const std::string& raw)
{
    bool ascii = true;
    for (unsigned char c : raw) if (c >= 0x80) ascii = false;
    if (ascii) return raw;
#ifdef _WIN32
    int n = MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, raw.data(), (int)raw.size(), nullptr, 0);
    if (n > 0)
    {
        std::wstring w(n, L'\0');
        MultiByteToWideChar(932, MB_ERR_INVALID_CHARS, raw.data(), (int)raw.size(), w.data(), n);
        int m = WideCharToMultiByte(CP_UTF8, 0, w.data(), n, nullptr, 0, nullptr, nullptr);
        std::string out(m, '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), n, out.data(), m, nullptr, nullptr);
        return out;
    }
#elif !defined(__ANDROID__)
    iconv_t cd = iconv_open("UTF-8", "CP932");
    if (cd != (iconv_t)-1)
    {
        std::string out(raw.size() * 3 + 4, '\0');
        char* in = const_cast<char*>(raw.data());
        char* o = out.data();
        size_t inLeft = raw.size(), outLeft = out.size();
        size_t r = iconv(cd, &in, &inLeft, &o, &outLeft);
        iconv_close(cd);
        if (r != (size_t)-1 && inLeft == 0)
        {
            out.resize(out.size() - outLeft);
            return out;
        }
    }
#endif
    // full-width digits and letters (Shift JIS 0x82 0x4F-0x58, 0x60-0x79, 0x81-0x9A: U+FF10-FF19,
    // FF21-FF3A, FF41-FF5A); any other byte becomes "_"
    std::string out;
    for (size_t i = 0; i < raw.size(); i++)
    {
        unsigned char c = (unsigned char)raw[i];
        if (c < 0x80) { out += (char)c; continue; }
        unsigned char d = i + 1 < raw.size() ? (unsigned char)raw[i + 1] : 0;
        uint32_t u = 0;
        if (c == 0x82 && d >= 0x4F && d <= 0x58) u = 0xFF10 + (d - 0x4F);
        else if (c == 0x82 && d >= 0x60 && d <= 0x79) u = 0xFF21 + (d - 0x60);
        else if (c == 0x82 && d >= 0x81 && d <= 0x9A) u = 0xFF41 + (d - 0x81);
        if (!u) { out += '_'; continue; }   // (always valid UTF-8: a path is made from it)
        out += (char)(0xE0 | (u >> 12));
        out += (char)(0x80 | ((u >> 6) & 0x3F));
        out += (char)(0x80 | (u & 0x3F));
        i++;
    }
    return out;
}

// A path below the install folder from UTF-8 text (never through the system's code page)
static std::filesystem::path Utf8Path(const std::string& s)
{
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

static std::string Lower(std::string s)
{
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

static void PutBE32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

bool Disc_Open(const std::string& dataDir, const std::string& isoPath, const std::vector<ModInfo>& mods)
{
    s_extents.clear();
    s_modFiles.clear();
    for (auto& kv : s_files) if (kv.second) fclose(kv.second);
    s_files.clear();
    s_dataDir = dataDir;
    // the installer saves the unencrypted area, so the ISO is only needed for older
    // DolphinTool extractions
    s_rawPath = dataDir + "/disc/unencrypted.bin";
    if (!std::filesystem::exists(s_rawPath)) s_rawPath = isoPath;
    std::string sys = dataDir + "/sys/";
    std::vector<uint8_t> boot, fst;
    if (!ReadWhole(sys + "boot.bin", boot) || boot.size() < 0x440)
    {
        LOG_ERROR("cannot read {}boot.bin", sys);
        return false;
    }
    memcpy(s_header, boot.data(), 0x440);
    if (!ReadWhole(sys + "fst.bin", fst) || fst.size() < 12)
    {
        LOG_ERROR("cannot read fst.bin");
        return false;
    }
    // a GameCube disc (magic at 0x1C) has no partitions, and its offsets (boot.bin, FST)
    // are byte offsets; a Wii partition stores them divided by 4
    g_isGameCube = BE32(&boot[0x1C]) == 0xC2339F3D;
    const int shift = g_isGameCube ? 0 : 2;
    uint64_t dolOff = (uint64_t)BE32(&boot[0x420]) << shift;
    uint64_t fstOff = (uint64_t)BE32(&boot[0x424]) << shift;
    AddExtent(0, 0x440, sys + "boot.bin");
    AddExtent(0x440, 0x2000, sys + "bi2.bin");
    {
        std::vector<uint8_t> apl;
        ReadWhole(sys + "apploader.img", apl);
        AddExtent(0x2440, apl.size(), sys + "apploader.img");
    }
    {
        std::vector<uint8_t> dol;
        ReadWhole(sys + "main.dol", dol);
        AddExtent(dolOff, dol.size(), sys + "main.dol");
    }
    AddExtent(fstOff, fst.size(), std::filesystem::path(), "fst");

    // Walk the FST
    struct FstFile { uint32_t entry; std::string rel; uint64_t offset; uint32_t size; };
    std::vector<FstFile> files;
    uint32_t numEntries = BE32(&fst[8]);
    // (the entries and their name table must lie in the file: a damaged fst.bin would read
    // past it, or a huge count wrap the multiplication)
    if (numEntries == 0 || (uint64_t)numEntries * 12 > fst.size())
    {
        LOG_ERROR("fst.bin is damaged ({} entries in {} bytes)", numEntries, fst.size());
        return false;
    }
    const uint8_t* strings = fst.data() + numEntries * 12;
    size_t stringsSize = fst.size() - (size_t)numEntries * 12;
    std::vector<std::pair<uint32_t, std::string>> dirStack;   // (end index, path relative to files/)
    dirStack.push_back({ numEntries, "" });
    for (uint32_t i = 1; i < numEntries; i++)
    {
        while (!dirStack.empty() && i >= dirStack.back().first)
            dirStack.pop_back();
        const uint8_t* e = fst.data() + i * 12;
        bool isDir = e[0] != 0;
        uint32_t nameOff = BE32(e) & 0xFFFFFF;
        if (dirStack.empty() || nameOff >= stringsSize)
        {
            LOG_ERROR("fst.bin is damaged (entry {})", i);
            return false;
        }
        std::string name = FstNameUtf8(
            std::string((const char*)strings + nameOff, strnlen((const char*)strings + nameOff, stringsSize - nameOff)));
        // (a name is a file below files/, read from the PC: one plain name, as the installer
        // checks: install/file_names.h)
        if (!FileName_IsPlain(name))
        {
            LOG_ERROR("fst.bin has a file name that can't be a file: \"{}\"", name);
            return false;
        }
        std::string rel = dirStack.back().second.empty() ? name : dirStack.back().second + "/" + name;
        if (isDir)
            dirStack.push_back({ BE32(e + 8), rel });
        else
            files.push_back({ i, rel, (uint64_t)BE32(e + 4) << shift, BE32(e + 8) });
    }

    // Mods: a replaced file is read from the mod. A file that is not larger keeps its place
    // on the disc; a larger one moves behind everything else. The FST the game reads (from
    // the disc and the copy in MEM1, Disc_Fst) gets the new offsets and sizes, so the sizes
    // the game sees and its reads always match the mod's file.
    std::vector<std::string> paths;
    for (auto& f : files) paths.push_back(f.rel);
    std::map<std::string, ModOverride> overlay = Mods_BuildOverlay(mods, paths, std::filesystem::path(dataDir + "/files"));
    uint64_t end = 0;
    for (auto& x : s_extents) end = std::max(end, x.offset + x.size);
    for (auto& f : files) end = std::max(end, f.offset + f.size);
    auto align = [](uint64_t v) { return (v + 0x7FFF) & ~0x7FFFull; };
    end = align(end);
    for (auto& f : files)
    {
        auto o = overlay.find(f.rel);
        if (o == overlay.end())
        {
            AddExtent(f.offset, f.size, std::filesystem::path(dataDir) / "files" / Utf8Path(f.rel), dataDir + "/files/" + f.rel);
            continue;
        }
        uint32_t size = (uint32_t)o->second.size;
        uint64_t off = f.offset;
        if (size > f.size)
        {
            off = end;
            end = align(end + size);
        }
        if ((off >> shift) > 0xFFFFFFFFull)
        {
            LOG_WARN("mods: no room for {} on the disc, using the original", f.rel);
            AddExtent(f.offset, f.size, std::filesystem::path(dataDir) / "files" / Utf8Path(f.rel), dataDir + "/files/" + f.rel);
            continue;
        }
        auto u8 = o->second.host.u8string();
        AddExtent(off, size, o->second.host, std::string(u8.begin(), u8.end()));
        s_modFiles[Lower(f.rel)] = o->second.host;
        uint8_t* e = fst.data() + f.entry * 12;
        PutBE32(e + 4, (uint32_t)(off >> shift));
        PutBE32(e + 8, size);
    }
    s_fst = std::move(fst);
    std::sort(s_extents.begin(), s_extents.end(), [](const Extent& a, const Extent& b) { return a.offset < b.offset; });

    // Find the data partition offset (partition table at 0x40000)
    FILE* iso = nullptr;
    if (g_isGameCube)
        s_partitionOffset = 0;   // the whole disc is the game's data
    else if (!fopen_s(&iso, s_rawPath.c_str(), "rb") && iso)
    {
        uint8_t pt[0x20] = {};   // (zeros when the read comes up short)
        _fseeki64(iso, 0x40000, SEEK_SET);
        fread(pt, 1, sizeof(pt), iso);
        // (the first partition group's count: a disc has a handful; a damaged one could
        // claim billions and wrap count * 8)
        uint32_t count = std::min<uint32_t>(BE32(pt), 64);
        uint64_t tableOff = (uint64_t)BE32(pt + 4) << 2;
        std::vector<uint8_t> tab((size_t)count * 8);
        _fseeki64(iso, tableOff, SEEK_SET);
        count = (uint32_t)(fread(tab.data(), 1, tab.size(), iso) / 8);   // (only what was read)
        for (uint32_t i = 0; i < count; i++)
        {
            if (BE32(&tab[i * 8 + 4]) == 0)
                s_partitionOffset = (uint64_t)BE32(&tab[i * 8]) << 2;
        }
        fclose(iso);
    }
    else
    {
        LOG_WARN("no disc/unencrypted.bin and ISO {} not available; raw disc reads will return zeros", isoPath);
    }
    LOG_INFO("disc: {} extents ({} from mods), game id {:.6}, data partition at {:x}", s_extents.size(), s_modFiles.size(),
             (const char*)s_header, s_partitionOffset);
    return true;
}

// The last disc files read (host paths), newest first: where a program the game loads in
// main.dol's place came from (runtime/cpu/cpu.cpp, for one the build hasn't recompiled)
static std::vector<std::filesystem::path> s_recent;

std::vector<std::filesystem::path> Disc_RecentFiles()
{
    std::lock_guard<std::mutex> lk(s_mutex);
    return s_recent;
}

bool Disc_ReadPartition(uint64_t offset, uint32_t length, uint8_t* out)
{
    std::lock_guard<std::mutex> lk(s_mutex);
    memset(out, 0, length);
    uint64_t end = offset + length;
    // first extent that might overlap
    auto it = std::upper_bound(s_extents.begin(), s_extents.end(), offset, [](uint64_t v, const Extent& e) { return v < e.offset; });
    if (it != s_extents.begin()) --it;
    bool any = false;
    for (; it != s_extents.end() && it->offset < end; ++it)
    {
        uint64_t s = std::max(offset, it->offset);
        uint64_t e = std::min(end, it->offset + it->size);
        if (s >= e) continue;
        if (it->host.empty())
        {
            memcpy(out + (s - offset), s_fst.data() + (s - it->offset), (size_t)(e - s));
            any = true;
            continue;
        }
        FILE* f = GetFile(it->path, it->host);
        if (!f) continue;
        if (s == it->offset) Tas_OnFileRead(it->path);
        // the files read last, newest first (Disc_RecentFiles)
        if (s_recent.empty() || s_recent.front() != it->host)
        {
            std::erase(s_recent, it->host);
            s_recent.insert(s_recent.begin(), it->host);
            if (s_recent.size() > 16) s_recent.pop_back();
        }
        _fseeki64(f, (int64_t)(s - it->offset), SEEK_SET);
        fread(out + (s - offset), 1, (size_t)(e - s), f);
        any = true;
    }
    if (!any)
        LOG_WARN("disc read {:x}+{:x} hits no file", offset, length);
    return true;
}

bool Disc_ReadRaw(uint64_t offset, uint32_t length, uint8_t* out)
{
    std::lock_guard<std::mutex> lk(s_mutex);
    memset(out, 0, length);
    FILE* f = GetFile(s_rawPath, std::filesystem::path(s_rawPath));
    if (!f) return false;
    _fseeki64(f, (int64_t)offset, SEEK_SET);
    fread(out, 1, length, f);
    return true;
}

const uint8_t* Disc_Header() { return s_header; }
const std::string& Disc_DataDir() { return s_dataDir; }
uint64_t Disc_PartitionOffset() { return s_partitionOffset; }
const std::vector<uint8_t>& Disc_Fst() { return s_fst; }

bool Disc_ReadFileByPath(const std::string& discPath, std::string& out)
{
    std::vector<uint8_t> v;
    auto mod = s_modFiles.find(Lower(discPath));
    if (!ReadWhole(mod != s_modFiles.end() ? mod->second : std::filesystem::path(s_dataDir) / "files" / Utf8Path(discPath), v))
        return false;
    out.assign((const char*)v.data(), v.size());
    return true;
}
