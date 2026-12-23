// SPDX-License-Identifier: GPL-3.0-or-later
#include "disc.h"
#include "../log.h"
#include "../mods/mods.h"
#include "../tas/tas.h"
#include "../hw/hw.h"
#include "../install/file_names.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#elif !defined(__ANDROID__)
#include <iconv.h>
#endif

namespace fs = std::filesystem;

// One piece of the data partition: `size` bytes at partition offset `offset`, read from the start
// of the host file `host` (empty: from the in-memory FST). `text` names it (the open-file cache's
// key and what the TAS runtime is told).
struct Extent
{
    uint64_t offset = 0;
    uint64_t size = 0;
    fs::path host;
    std::string text;
};

// True for a GameCube disc; Disc_Open decides it from the header. Declared in hw/hw.h; it lives
// here because Disc_Open is the first to know.
bool g_isGameCube = false;

// Filled in by Disc_Open. The image file is the disc image or disc/unencrypted.bin; the file
// table has the entries of mod-replaced files repointed.
static std::string s_dataDir;                       // the installed game folder, as passed in
static fs::path s_imageHostFile;                          // image file on the host, or empty when there is none
static uint8_t s_discHeaderCopy[0x440];                     // copy of boot.bin's opening bytes
static std::vector<uint8_t> s_presentedFileTable;                  // file table as the game is given it
static uint64_t s_dataPartitionStart = 0;              // image offset where the data partition begins
static std::map<std::string, fs::path> s_replaced;  // lower-cased path under files/ -> mod file on the host
static std::vector<Extent> s_sortedPieces;               // partition pieces in ascending offset order

// Reader side: the mutex covers the reads, the open-file cache and the list after it
static std::mutex s_lock;
// The recent list tells runtime/cpu/cpu.cpp where a program the game loads in main.dol's place
// came from (for one the build hasn't recompiled)
static std::vector<fs::path> s_recent;              // host files by last use, latest at the front

// Host files kept open between reads, by their text. More than 64 at once: all are closed and the
// cache starts again (a game that reads many small files keeps going without running out of
// handles). Callers hold s_lock.
static std::map<std::string, FILE*> s_open;

static void CloseAll()
{
    for (auto& [text, f] : s_open)
        if (f) fclose(f);
    s_open.clear();
}

// The stream for a piece's host file, served from s_open under the piece text when present;
// null when the file can't be opened (nothing is remembered then, so the next call retries)
static FILE* OpenCached(const std::string& pieceText, const fs::path& hostPath)
{
    if (const auto cached = s_open.find(pieceText); cached != s_open.end()) return cached->second;
    if (s_open.size() >= 64) CloseAll();
    FILE* opened = nullptr;
#ifdef _WIN32
    // Other processes keep full access meanwhile: a mod manager may overwrite or remove the file,
    // and this stream goes on reading the version it was given; the next game start reads the new one
    const HANDLE handle = CreateFileW(hostPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle != INVALID_HANDLE_VALUE)
    {
        const int descriptor = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_RDONLY | _O_BINARY);
        if (descriptor == -1) CloseHandle(handle);
        else
        {
            opened = _fdopen(descriptor, "rb");
            if (opened == nullptr) _close(descriptor);   // (the descriptor owns the handle now)
        }
    }
#else
    opened = std::fopen(hostPath.c_str(), "rb");
#endif
    if (opened != nullptr) s_open.emplace(pieceText, opened);
    return opened;
}

// Loads all bytes of a host file into `contents`; false when it won't open or a read fails
static bool HostFileToBuffer(const fs::path& hostPath, std::vector<uint8_t>& contents)
{
    contents.clear();
#ifdef _WIN32
    FILE* stream = _wfopen(hostPath.c_str(), L"rb");
#else
    FILE* stream = std::fopen(hostPath.c_str(), "rb");
#endif
    if (stream == nullptr) return false;
    std::vector<uint8_t> chunk(0x10000);
    size_t chunkLength = 0;
    while ((chunkLength = fread(chunk.data(), 1, chunk.size(), stream)) != 0)
        contents.insert(contents.end(), chunk.data(), chunk.data() + chunkLength);
    const bool readWithoutError = ferror(stream) == 0;
    fclose(stream);
    return readWithoutError;
}

static uint32_t Be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

// Puts a piece on the list; an empty one (no bytes) is left out
static void AppendPiece(std::vector<Extent>& pieceList, uint64_t pieceOffset, uint64_t pieceSize, const fs::path& hostPath,
                      const std::string& pieceText)
{
    if (pieceSize == 0) return;
    pieceList.push_back(Extent{pieceOffset, pieceSize, hostPath, pieceText});
}

// Forward-slash spelling of a host path, carried as UTF-8 bytes in a plain string
static std::string PathText(const fs::path& hostPath)
{
    const std::u8string generic = hostPath.generic_u8string();
    return std::string(reinterpret_cast<const char*>(generic.data()), generic.size());
}

// A host path as UTF-8 text in the platform's own form (backslashes on Windows): how a mod's
// replacement file is named to the TAS runtime and in log lines
static std::string NativeText(const fs::path& p)
{
    fs::path native = p;
    native.make_preferred();
    const std::u8string u = native.u8string();
    return std::string(u.begin(), u.end());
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

// Path whose bytes are taken as UTF-8 as they stand, so the system code page never touches them
static fs::path Utf8Path(const std::string& text)
{
    const std::u8string_view utf8Bytes(reinterpret_cast<const char8_t*>(text.data()), text.size());
    return fs::path(utf8Bytes);
}

// Only the ASCII letters A-Z get folded; bytes of any other value are kept
static std::string Lower(std::string text)
{
    for (char& character : text)
        if ('A' <= character && character <= 'Z') character = static_cast<char>(character + ('a' - 'A'));
    return text;
}

// The disc's byte order: `value` stored at dst, most significant byte first
static void StoreBE32(uint8_t* dst, uint32_t value)
{
    for (int i = 3; i >= 0; i--, value >>= 8)
        dst[i] = static_cast<uint8_t>(value & 0xFF);
}

static uint64_t FileSize(const fs::path& p)
{
    std::error_code ec;
    const uint64_t n = fs::file_size(p, ec);
    return ec ? 0 : n;
}

// Rounds a partition offset up to the next 32 KiB boundary (where moved mod files start)
static uint64_t AlignUp32K(uint64_t at)
{
    constexpr uint64_t step = 0x8000;
    return (at + step - 1) & ~(step - 1);
}

// The offset of the data partition: the first partition group's table (pointer at 0x40000:
// count, then the table's offset >> 2), its entry of type 0 (each: offset >> 2, type)
static uint64_t FindDataPartition()
{
    if (s_imageHostFile.empty())
    {
        LOG_WARN("disc: no disc image to read the partition table from; assuming offset 0");
        return 0;
    }
    std::vector<uint8_t> head(8);
    if (!Disc_ReadRaw(0x40000, 8, head.data()))
    {
        LOG_WARN("disc: could not read the partition table of {}; assuming offset 0", PathText(s_imageHostFile));
        return 0;
    }
    uint32_t count = std::min<uint32_t>(Be32(&head[0]), 64);
    const uint64_t table = (uint64_t)Be32(&head[4]) << 2;
    std::vector<uint8_t> entries(count * 8u);
    if (count && !Disc_ReadRaw(table, (uint32_t)entries.size(), entries.data())) count = 0;
    // (a short image: only the entries that could be read)
    const uint64_t rawSize = FileSize(s_imageHostFile);
    if (table < rawSize) count = (uint32_t)std::min<uint64_t>(count, (rawSize - table) / 8);
    else count = 0;
    // Walk every entry and keep the last one typed 0 (data); its first word is the offset / 4
    bool haveData = false;
    uint64_t dataOffset = 0;
    for (uint32_t i = 0; i < count; i++)
    {
        const uint8_t* entry = &entries[i * 8u];
        if (Be32(entry + 4) != 0) continue;   // (update, channel and other partition types)
        dataOffset = (uint64_t)Be32(entry) << 2;
        haveData = true;
    }
    if (!haveData)
        LOG_WARN("disc: no entry of the data type in the partition table of {}; the partition is taken to start at 0",
                 PathText(s_imageHostFile));
    return haveData ? dataOffset : uint64_t{0};
}

bool Disc_Open(const std::string& dataDir, const std::string& isoPath, const std::vector<ModInfo>& mods)
{
    std::unique_lock g(s_lock);
    CloseAll();
    s_sortedPieces.clear();
    s_presentedFileTable.clear();
    s_replaced.clear();
    s_recent.clear();
    std::memset(s_discHeaderCopy, 0, sizeof(s_discHeaderCopy));
    s_dataPartitionStart = 0;
    s_dataDir = dataDir;

    const fs::path dir = Utf8Path(dataDir), sys = dir / "sys", filesDir = dir / "files";
    const fs::path unencrypted = dir / "disc" / "unencrypted.bin";
    std::error_code ec;
    s_imageHostFile = fs::exists(unencrypted, ec) ? unencrypted : Utf8Path(isoPath);

    std::vector<uint8_t> fst;    // sys/fst.bin, loaded below
    std::vector<uint8_t> boot;   // sys/boot.bin, loaded below
    if (!HostFileToBuffer(sys / "boot.bin", boot) || boot.size() < 0x440)
    {
        LOG_ERROR("disc: {} is missing or too short", PathText(sys / "boot.bin"));
        return false;
    }
    if (!HostFileToBuffer(sys / "fst.bin", fst) || fst.size() < 12)
    {
        LOG_ERROR("disc: {} is missing or too short", PathText(sys / "fst.bin"));
        return false;
    }
    std::memcpy(s_discHeaderCopy, boot.data(), 0x440);

    // GameCube discs have their magic word at 0x1C; their offsets are bytes, a Wii disc's bytes / 4
    g_isGameCube = Be32(&boot[0x1C]) == 0xC2339F3D;
    const int shift = g_isGameCube ? 0 : 2;
    const uint64_t dolOffset = (uint64_t)Be32(&boot[0x420]) << shift;
    const uint64_t fstOffset = (uint64_t)Be32(&boot[0x424]) << shift;

    // ---- the FST (YAGCD: 12-byte entries; the root's +8 is the entry count; names after them)
    const uint32_t count = Be32(&fst[8]);
    if (count == 0 || (uint64_t)count * 12 > fst.size())
    {
        LOG_ERROR("disc: fst.bin is damaged (it says {} entries in {} bytes)", count, fst.size());
        return false;
    }
    const size_t namesAt = (size_t)count * 12, namesSize = fst.size() - namesAt;
    struct FileEntry { uint32_t index; std::string path; uint64_t offset; uint32_t size; };
    std::vector<FileEntry> files;
    struct Dir { uint32_t end; std::string prefix; };
    std::vector<Dir> dirs = {{count, ""}};
    for (uint32_t i = 1; i < count; i++)
    {
        const uint8_t* e = &fst[i * 12];
        while (dirs.size() > 1 && i >= dirs.back().end) dirs.pop_back();
        const uint32_t nameLocation = Be32(e) & 0xFFFFFF;
        if (nameLocation >= namesSize || !std::memchr(&fst[namesAt + nameLocation], 0, namesSize - nameLocation))
        {
            LOG_ERROR("disc: fst.bin is damaged (entry {} has its name outside the name table)", i);
            return false;
        }
        const std::string name = FstNameUtf8((const char*)&fst[namesAt + nameLocation]);
        if (!FileName_IsPlain(name))
        {
            LOG_ERROR("disc: fst.bin has a file name that can't be a file on this computer: \"{}\"", name);
            return false;
        }
        const std::string path = dirs.back().prefix + name;
        if (e[0] != 0)
        {
            const uint32_t end = Be32(e + 8);
            if (end <= i || end > dirs.back().end)
            {
                LOG_ERROR("disc: fst.bin is damaged (folder entry {} ends outside its parent)", i);
                return false;
            }
            // (every folder's whole path is kept while its files are read: thousands of folders in
            // each other would take gigabytes; no game's disc has more than a handful)
            if (dirs.size() > 128)
            {
                LOG_ERROR("disc: fst.bin is damaged (folder entry {} is more than 128 folders deep)", i);
                return false;
            }
            dirs.push_back({end, path + "/"});
        }
        else
        {
            files.push_back({i, path, (uint64_t)Be32(e + 4) << shift, Be32(e + 8)});
        }
    }

    // Each extent's text (TAS "file" waits, log lines): the data folder exactly as given, then
    // /sys/<name> for the system files or /files/<FST path> for a disc file; the FST's text is "fst" (never reported)
    const auto sysText = [&](const char* name) { return dataDir + "/sys/" + name; };
    const auto discText = [&](const std::string& path) { return dataDir + "/files/" + path; };

    // ---- the system area
    std::vector<Extent> list;
    AppendPiece(list, 0, 0x440, sys / "boot.bin", sysText("boot.bin"));
    AppendPiece(list, 0x440, 0x2000, sys / "bi2.bin", sysText("bi2.bin"));
    AppendPiece(list, 0x2440, FileSize(sys / "apploader.img"), sys / "apploader.img", sysText("apploader.img"));
    AppendPiece(list, dolOffset, FileSize(sys / "main.dol"), sys / "main.dol", sysText("main.dol"));
    AppendPiece(list, fstOffset, fst.size(), {}, "fst");

    // ---- the mods' files
    std::vector<std::string> discPaths;
    for (const FileEntry& f : files) discPaths.push_back(f.path);
    const std::map<std::string, ModOverride> overlay = Mods_BuildOverlay(mods, discPaths, filesDir);
    // First free byte past the system area and every disc file, on a 32 KiB boundary: larger
    // mod files are stacked from here
    uint64_t end = 0;
    for (const Extent& x : list) end = std::max(end, x.offset + x.size);
    for (const FileEntry& f : files) end = std::max(end, f.offset + f.size);
    end = AlignUp32K(end);
    size_t fromMods = 0;
    for (const FileEntry& f : files)
    {
        const auto it = overlay.find(f.path);
        if (it == overlay.end())
        {
            AppendPiece(list, f.offset, f.size, filesDir / Utf8Path(f.path), discText(f.path));
            continue;
        }
        const ModOverride& m = it->second;
        uint64_t offset = f.offset;
        if (m.size > f.size)
        {
            // (larger than the original: placed after everything else)
            offset = end;
            if ((offset >> shift) > 0xFFFFFFFFull || m.size > 0xFFFFFFFFull)
            {
                LOG_WARN("disc: {} from a mod does not fit on the disc; the game's own file is used", f.path);
                AppendPiece(list, f.offset, f.size, filesDir / Utf8Path(f.path), discText(f.path));   // (disc form)
                continue;
            }
            end = AlignUp32K(offset + m.size);
        }
        AppendPiece(list, offset, m.size, m.host, NativeText(m.host));   // (the mod's file, native form)
        uint8_t* entry = fst.data() + f.index * 12;   // (the file's FST entry: +4 offset, +8 size)
        StoreBE32(entry + 4, (uint32_t)(offset >> shift));
        StoreBE32(entry + 8, (uint32_t)m.size);
        s_replaced[Lower(f.path)] = m.host;
        fromMods++;
    }
    std::sort(list.begin(), list.end(), [](const Extent& a, const Extent& b) { return a.offset < b.offset; });
    s_sortedPieces = std::move(list);
    s_presentedFileTable = std::move(fst);

    // ---- where the data partition is (Wii)
    g.unlock();   // (Disc_ReadRaw takes the lock)
    if (!g_isGameCube) s_dataPartitionStart = FindDataPartition();
    LOG_INFO("disc: {} pieces ({} from mods), game {}, data partition at {:#x}", s_sortedPieces.size(), fromMods,
             std::string((const char*)s_discHeaderCopy, 6), s_dataPartitionStart);
    return true;
}

std::vector<std::filesystem::path> Disc_RecentFiles()
{
    std::lock_guard g(s_lock);
    return s_recent;
}

// (s_lock held) a host file was read: to the front of the recent list
static void NoteRecent(const fs::path& p)
{
    const auto it = std::find(s_recent.begin(), s_recent.end(), p);
    if (it != s_recent.end()) s_recent.erase(it);
    s_recent.insert(s_recent.begin(), p);
    if (s_recent.size() > 16) s_recent.resize(16);
}

bool Disc_ReadPartition(uint64_t offset, uint32_t len, uint8_t* out)
{
    std::memset(out, 0, len);   // (gaps between pieces read as zero)
    if (len == 0) return true;
    const uint64_t stop = offset + len;
    bool touched = false;
    {
        std::lock_guard g(s_lock);
        // Pieces are sorted and don't overlap, so their ends are sorted too: binary-search the
        // first piece that ends after `offset`, then walk forward while pieces start before `stop`
        auto it = std::upper_bound(s_sortedPieces.begin(), s_sortedPieces.end(), offset,
                                   [](uint64_t at, const Extent& x) { return at < x.offset + x.size; });
        for (; it != s_sortedPieces.end() && it->offset < stop; ++it)
        {
            const Extent& x = *it;
            touched = true;
            const uint64_t from = std::max(offset, x.offset);         // first byte copied (partition)
            const uint64_t to = std::min(stop, x.offset + x.size);    // one past the last
            const uint64_t inPiece = from - x.offset;                 // where that is inside the piece
            const size_t n = (size_t)(to - from);
            uint8_t* dst = out + (from - offset);
            // the TAS runtime hears about a host file when a read covers its first byte, once the
            // file has opened; reads of the in-memory FST are not reported (as the previous build)
            const bool first = x.offset >= offset;
            if (x.host.empty())
            {
                // the in-memory FST; anything past its end stays zero
                if (inPiece < s_presentedFileTable.size())
                    std::memcpy(dst, s_presentedFileTable.data() + inPiece, std::min<uint64_t>(n, s_presentedFileTable.size() - inPiece));
                continue;
            }
            FILE* f = OpenCached(x.text, x.host);
            if (!f)
            {
                LOG_WARN("disc: could not open {}; its part of the read stays zero", x.text);
                continue;
            }
            if (first) Tas_OnFileRead(x.text);
            if (_fseeki64(f, (int64_t)inPiece, SEEK_SET) == 0) (void)fread(dst, 1, n, f);
            NoteRecent(x.host);
        }
    }
    if (!touched) LOG_WARN("disc: reading {:#x} bytes from {:#x} hits no piece of the disc", len, offset);
    return true;
}

uint64_t Disc_PartitionOffset() { return s_dataPartitionStart; }

const uint8_t* Disc_Header() { return s_discHeaderCopy; }

const std::vector<uint8_t>& Disc_Fst() { return s_presentedFileTable; }

const std::string& Disc_DataDir() { return s_dataDir; }

bool Disc_ReadRaw(uint64_t imageOffset, uint32_t length, uint8_t* destination)
{
    std::memset(destination, 0, length);   // (whatever the image does not supply reads as zero)
    std::lock_guard guard(s_lock);
    FILE* image = s_imageHostFile.empty() ? nullptr : OpenCached(PathText(s_imageHostFile), s_imageHostFile);
    if (image != nullptr && _fseeki64(image, static_cast<int64_t>(imageOffset), SEEK_SET) == 0)
        static_cast<void>(fread(destination, 1, length, image));
    return image != nullptr;
}

bool Disc_ReadFileByPath(const std::string& discPath, std::string& out)
{
    fs::path host;
    {
        std::lock_guard g(s_lock);
        const auto it = s_replaced.find(Lower(discPath));
        host = it != s_replaced.end() ? it->second : Utf8Path(s_dataDir) / "files" / Utf8Path(discPath);
    }
    std::vector<uint8_t> bytes;
    if (!HostFileToBuffer(host, bytes)) return false;
    out.assign(bytes.begin(), bytes.end());
    return true;
}
