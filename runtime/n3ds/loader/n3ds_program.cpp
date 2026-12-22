// SPDX-License-Identifier: GPL-3.0-or-later
// 3DS game files (n3ds_program.h). The formats (NCSD, NCCH, ExHeader, ExeFS, RomFS, SMDH, 3DSX)
// are publicly described. Where a description leaves something open this follows Azahar, the 3DS
// family's base emulator (src/core/file_sys/ncch_container.cpp and src/core/loader/3dsx.cpp,
// commit 47578f8, GPL-3.0-or-later): which partition is the game, how the code is laid out, how
// the code is decompressed, how homebrew is relocated.
//
// Nothing read from the file is trusted: every offset and size is checked before use.
#include "n3ds_program.h"

#include <algorithm>
#include <cstring>

#include "sha256.h"

namespace n3ds
{
namespace
{
constexpr uint32_t kPage = 0x1000;
constexpr uint32_t kMaxCode = 128u << 20;   // more than a New 3DS game's whole memory: not a real size

uint16_t U16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t U32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
uint64_t U64(const uint8_t* p) { return U32(p) | (uint64_t)U32(p + 4) << 32; }
void PutU32(uint8_t* p, uint32_t v)
{
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
bool Is(const uint8_t* p, const char (&magic)[5]) { return std::memcmp(p, magic, 4) == 0; }
uint64_t Pages(uint64_t size) { return (size + kPage - 1) & ~(uint64_t)(kPage - 1); }

// A text field that ends at its first zero or at its end
std::string Text(const uint8_t* p, size_t size)
{
    size_t n = 0;
    while (n < size && p[n] >= 0x20 && p[n] < 0x7F) n++;
    return std::string((const char*)p, n);
}
void AppendUtf8(std::string& out, uint32_t c)
{
    if (c < 0x80)
    {
        out += (char)c;
        return;
    }
    const int more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;   // bytes after the first
    constexpr uint8_t kFirst[4] = { 0, 0xC0, 0xE0, 0xF0 };
    out += (char)(kFirst[more] | c >> (6 * more));
    for (int i = more - 1; i >= 0; i--) out += (char)(0x80 | (c >> (6 * i) & 63));
}
std::string Utf16(const uint8_t* p, size_t units)
{
    std::string out;
    for (size_t i = 0; i < units; i++)
    {
        uint32_t c = U16(p + 2 * i);
        if (c == 0) break;
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < units && (U16(p + 2 * i + 2) & 0xFC00) == 0xDC00)
        {
            i++;
            c = 0x10000 + ((c & 0x3FF) << 10) + (U16(p + 2 * i) & 0x3FF);
        }
        else if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
        AppendUtf8(out, c == '\n' ? ' ' : c);   // (long names are broken over two lines)
    }
    return out;
}

LoadResult Fail(LoadStatus status, std::string message) { return { status, std::move(message), {} }; }
LoadResult Damaged(const std::string& what)
{
    return Fail(LoadStatus::Damaged, "This 3DS file is damaged or incomplete (" + what + ").");
}
LoadResult Encrypted()
{
    return Fail(LoadStatus::Encrypted, "This 3DS game file is encrypted, and RecompArch can't read encrypted files. "
                                       "It takes decrypted files made from games you own.");
}

bool ReadBytes(ByteSource& file, uint64_t offset, uint64_t size, std::vector<uint8_t>& out)
{
    if (offset > file.Size() || size > file.Size() - offset) return false;
    out.resize((size_t)size);
    return file.Read(offset, out.data(), out.size());
}
bool HashMatches(ByteSource& file, uint64_t offset, uint64_t size, const uint8_t* expected)
{
    if (offset > file.Size() || size > file.Size() - offset) return false;
    std::vector<uint8_t> piece((size_t)std::min<uint64_t>(size, 1u << 20));
    Sha256 hash;
    while (size)
    {
        const size_t take = (size_t)std::min<uint64_t>(size, piece.size());
        if (!file.Read(offset, piece.data(), take)) return false;
        hash.Add(piece.data(), take);
        offset += take;
        size -= take;
    }
    return std::memcmp(hash.Finish().data(), expected, 32) == 0;
}

// SMDH: the icon file, with the names. 16 languages of 0x200 bytes: short name (0x40 letters), long
// name (0x80), publisher (0x40); English is the second.
void ReadNames(const std::vector<uint8_t>& smdh, Program& out)
{
    if (smdh.size() < 8 + 16 * 0x200 || !Is(smdh.data(), "SMDH")) return;
    for (int language : { 1, 0, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 })
    {
        const uint8_t* title = smdh.data() + 8 + language * 0x200;
        out.name = Utf16(title, 0x40);
        if (out.name.empty()) out.name = Utf16(title + 0x80, 0x80);
        out.publisher = Utf16(title + 0x180, 0x40);
        if (!out.name.empty()) return;
    }
}

bool EndsWith(const std::string& text, const char* lowerCaseEnd)
{
    const size_t n = std::strlen(lowerCaseEnd);
    if (text.size() < n) return false;
    for (size_t i = 0; i < n; i++)
    {
        const char c = text[text.size() - n + i];
        if ((c >= 'A' && c <= 'Z' ? c + 32 : c) != lowerCaseEnd[i]) return false;
    }
    return true;
}
// Walks over the file table of the RomFS: notes the code modules among the game's files, and checks
// that every file really is there. A dump or download that stopped too early is the commonest damage,
// and the game would only notice while it is played.
enum class FileTable { Good, Unreadable, FilesMissing };
FileTable ReadFileTable(ByteSource& file, Program& out)
{
    uint8_t h[0x28];
    if (out.romFs.size < sizeof h || !file.Read(out.romFs.offset, h, sizeof h)) return FileTable::FilesMissing;
    if (U32(h) != sizeof h) return FileTable::Unreadable;
    const uint32_t tableOffset = U32(h + 0x1C), tableSize = U32(h + 0x20), dataOffset = U32(h + 0x24);
    if (tableOffset > out.romFs.size || tableSize > out.romFs.size - tableOffset || dataOffset > out.romFs.size) return FileTable::FilesMissing;
    const uint64_t room = out.romFs.size - dataOffset;
    std::vector<uint8_t> table;
    if (!ReadBytes(file, out.romFs.offset + tableOffset, tableSize, table)) return FileTable::FilesMissing;
    for (size_t at = 0; at + 0x20 <= table.size();)
    {
        const uint8_t* entry = table.data() + at;
        const uint64_t offset = U64(entry + 8), size = U64(entry + 16);
        const uint32_t nameBytes = U32(entry + 28);
        if (nameBytes > table.size() - at - 0x20) return FileTable::Unreadable;
        if (size && (offset > room || size > room - offset)) return FileTable::FilesMissing;
        const std::string name = Utf16(entry + 0x20, nameBytes / 2);
        if (EndsWith(name, ".cro") || EndsWith(name, ".crs"))
            out.modules.push_back({ name, { out.romFs.offset + dataOffset + offset, size } });
        at += 0x20 + (((size_t)nameBytes + 3) & ~(size_t)3);
    }
    return FileTable::Good;
}

// Cuts the code file into its three parts: text, read-only and data follow each other in whole pages
bool PlaceCode(const std::vector<uint8_t>& code, const uint8_t* exheader, Program& out)
{
    Segment* parts[3] = { &out.text, &out.readOnly, &out.data };
    uint64_t at = 0;
    for (int i = 0; i < 3; i++)
    {
        const uint8_t* info = exheader + 0x10 * (i + 1);
        const uint32_t address = U32(info), pages = U32(info + 4), size = U32(info + 8);
        const uint64_t room = (uint64_t)pages * kPage;
        const uint64_t zeroed = i == 2 ? Pages(U32(exheader + 0x3C)) : 0;
        if ((address & (kPage - 1)) || size > room || room > kMaxCode || zeroed > kMaxCode) return false;
        if (address + room + zeroed > 0x40000000ull) return false;   // (a game's own memory ends below this)
        // (the last part of the code file may stop at its last byte instead of filling its page)
        if (size && (at > code.size() || size > code.size() - at)) return false;
        parts[i]->address = address;
        parts[i]->memorySize = (uint32_t)(room + zeroed);
        if (size) parts[i]->bytes.assign(code.begin() + (ptrdiff_t)at, code.begin() + (ptrdiff_t)(at + size));
        at += room;
    }
    // in memory they must not lie on top of each other
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < i; j++)
            if (parts[i]->address < (uint64_t)parts[j]->address + parts[j]->memorySize &&
                parts[j]->address < (uint64_t)parts[i]->address + parts[i]->memorySize)
                return false;
    return out.text.bytes.size() >= 4;
}

// NCCH: the container of one program, at `base` in the file
LoadResult LoadProgram(ByteSource& file, uint64_t base, Program& out)
{
    uint8_t h[0x200];
    if (!file.Read(base, h, sizeof h)) return Damaged("the program's header is missing");
    if (!Is(h + 0x100, "NCCH")) return Damaged("the program's header isn't one");
    const uint8_t* flags = h + 0x188;
    if (flags[6] > 8) return Damaged("the header has an impossible unit size");
    const uint64_t unit = 0x200ull << flags[6];
    const auto range = [&](int at) { return FileRange{ base + U32(h + at) * unit, U32(h + at + 4) * unit }; };
    const FileRange exefs = range(0x1A0), romfs = range(0x1B0);
    const bool saysEncrypted = !(flags[7] & 4), noRomFs = flags[7] & 2;
    out.titleId = U64(h + 0x118);
    out.productCode = Text(h + 0x150, 0x10);
    out.version = U16(h + 0x112);
    out.newModelOnly = flags[4] == 2;
    if (!(flags[5] & 2) || U32(h + 0x180) == 0 || exefs.size == 0)
        return Fail(LoadStatus::NoProgram, "This 3DS file holds no game that can be run, only data (a manual or an add-on).");

    const auto isWhole = [&](const FileRange& r) { return r.offset <= file.Size() && r.size <= file.Size() - r.offset; };
    std::vector<uint8_t> exheader, header;
    if (!ReadBytes(file, base + 0x200, 0x800, exheader) || !isWhole(exefs) || !ReadBytes(file, exefs.offset, 0x200, header))
        return Damaged("it ends before the program does");

    // The header has a mark for "not encrypted", and hashes of the readable contents. A file can be
    // readable although its mark was never set; then every hash matches, and only then is it
    // taken. Every part counts, because each can be encrypted on its own.
    bool allMatch = HashMatches(file, base + 0x200, 0x400, h + 0x160) &&
                    HashMatches(file, exefs.offset, (uint64_t)U32(h + 0x1A8) * unit, h + 0x1C0);
    bool codeMatches = false, haveCode = false;
    std::vector<uint8_t> code, icon;
    for (int i = 0; i < 8; i++)
    {
        const uint8_t* entry = header.data() + 0x10 * i;
        const uint32_t offset = U32(entry + 8), size = U32(entry + 12);
        if (size == 0) continue;
        if (0x200ull + offset + size > exefs.size)
        {
            allMatch = false;
            continue;
        }
        const uint64_t at = exefs.offset + 0x200 + offset;
        const bool matches = HashMatches(file, at, size, header.data() + 0x1E0 - 0x20 * i);
        allMatch &= matches;
        if (std::memcmp(entry, ".code\0\0", 8) == 0 && size <= kMaxCode)
        {
            haveCode = ReadBytes(file, at, size, code);
            codeMatches = matches;
        }
        if (std::memcmp(entry, "icon\0\0\0", 8) == 0 && size <= 0x10000) ReadBytes(file, at, size, icon);
    }
    uint8_t ivfc[4] = {};
    const bool hasRomFs = !noRomFs && romfs.size > kPage;
    if (hasRomFs)
    {
        if (!isWhole(romfs) || !file.Read(romfs.offset, ivfc, 4)) return Damaged("it ends before the game's files do");
        if (saysEncrypted) allMatch &= HashMatches(file, romfs.offset, (uint64_t)U32(h + 0x1B8) * unit, h + 0x1E0);
    }
    LoadResult result;
    if (saysEncrypted)
    {
        if (!allMatch || !haveCode) return Encrypted();
        result.warnings.push_back("the file isn't marked as decrypted, but every hash of its contents matches");
    }
    if (!haveCode) return Damaged("the program's code is missing");
    if (!codeMatches) result.warnings.push_back("the code doesn't match the file's own hash: it was changed (a mod or a patch)");
    if (hasRomFs && !Is(ivfc, "IVFC")) return Damaged("the game's files aren't readable");

    if (exheader[0x0D] & 1)
    {
        std::vector<uint8_t> plain;
        if (!DecompressCode(code, plain)) return Damaged("the program's code can't be unpacked");
        code = std::move(plain);
    }
    if (!PlaceCode(code, exheader.data(), out)) return Damaged("the program's memory layout makes no sense");
    out.entry = out.text.address;
    out.stackSize = U32(&exheader[0x1C]);
    out.saveDataSize = U64(&exheader[0x1C0]);
    const uint8_t* access = &exheader[0x200];   // what the program may do
    out.wantsL2Cache = access[0x0C] & 1;
    out.wants804MHz = access[0x0C] & 2;
    out.newModelMemoryMode = access[0x0D] & 15;
    out.mainCore = access[0x0E] & 3;
    out.memoryMode = access[0x0E] >> 4;
    out.mainPriority = access[0x0F];
    for (int i = 0; i < 34; i++)
    {
        const std::string service = Text(access + 0x50 + 8 * i, 8);
        if (!service.empty()) out.services.push_back(service);
    }
    for (int i = 0; i < 28; i++) out.kernelCapabilities[i] = U32(access + 0x170 + 4 * i);
    ReadNames(icon, out);
    if (hasRomFs)
    {
        // the hash tree's header takes the first page; the file system follows it
        out.romFs = { romfs.offset + kPage, romfs.size - kPage };
        const FileTable table = ReadFileTable(file, out);
        if (table == FileTable::FilesMissing) return Damaged("some of the game's files are missing");
        if (table == FileTable::Unreadable) result.warnings.push_back("the list of the game's files couldn't be read");
    }
    return result;
}

// 3DSX: homebrew, a relocatable program
LoadResult LoadHomebrew(ByteSource& file, Program& out)
{
    constexpr uint32_t kBase = 0x00100000;   // where every 3DS program starts
    uint8_t h[0x2C] = {};
    if (!file.Read(0, h, 0x20)) return Damaged("its header is cut short");
    const uint32_t headerSize = U16(h + 4), tableHeaderSize = U16(h + 6);
    if (headerSize < 0x20 || tableHeaderSize < 8 || (tableHeaderSize & 3)) return Damaged("its header makes no sense");
    const bool extended = headerSize >= sizeof h && file.Read(0, h, sizeof h);
    const uint32_t zeroed = U32(h + 0x1C);
    const uint32_t sizes[3] = { U32(h + 0x10), U32(h + 0x14), U32(h + 0x18) };   // (data: with the zeroed part)
    if (sizes[0] < 4 || sizes[0] > kMaxCode || sizes[1] > kMaxCode || sizes[2] > kMaxCode || zeroed > sizes[2])
        return Damaged("its header makes no sense");

    Segment* parts[3] = { &out.text, &out.readOnly, &out.data };
    uint32_t starts[4] = {};   // of each part, counted from the program's start
    for (int i = 0; i < 3; i++) starts[i + 1] = starts[i] + (uint32_t)Pages(sizes[i]);
    uint64_t at = headerSize;
    std::vector<uint8_t> tableHeaders;
    if (!ReadBytes(file, at, 3 * (uint64_t)tableHeaderSize, tableHeaders)) return Damaged("it ends too early");
    at += tableHeaders.size();
    for (int i = 0; i < 3; i++)
    {
        const uint32_t stored = i == 2 ? sizes[i] - zeroed : sizes[i];
        parts[i]->address = kBase + starts[i];
        parts[i]->memorySize = starts[i + 1] - starts[i];
        if (!ReadBytes(file, at, stored, parts[i]->bytes)) return Damaged("it ends too early");
        at += stored;
    }

    // Each part has a list of words that hold an offset into the program and need its address
    // (first table) or their distance to it (second): "skip so many words, patch so many".
    // A further table has no known meaning; it is stepped over, as Azahar does.
    for (int i = 0; i < 3; i++)
        for (uint32_t table = 0; table < tableHeaderSize / 4; table++)
        {
            const uint32_t entries = U32(&tableHeaders[i * tableHeaderSize + 4 * table]);
            std::vector<uint8_t> list;
            if (!ReadBytes(file, at, 4 * (uint64_t)entries, list)) return Damaged("its relocation table is cut short");
            at += list.size();
            if (table > 1) continue;
            uint64_t word = 0;
            for (uint32_t e = 0; e < entries; e++)
            {
                word += U16(&list[4 * e]);
                for (uint32_t left = U16(&list[4 * e + 2]); left; left--, word++)
                {
                    std::vector<uint8_t>& bytes = parts[i]->bytes;
                    if (word * 4 + 4 > bytes.size()) return Damaged("a relocation points outside the program");
                    const uint32_t value = U32(&bytes[word * 4]), kind = value >> 28, target = value & 0x0FFFFFFF;
                    if (target > starts[3]) return Damaged("a relocation points outside the program");
                    if (table == 0 ? kind != 0 : kind > 1) return Damaged("it has an unknown kind of relocation");
                    uint32_t patched = kBase + target;
                    if (table == 1) patched -= parts[i]->address + (uint32_t)word * 4;
                    if (kind == 1) patched &= 0x7FFFFFFF;   // (the top bit means something else in unwind tables)
                    PutU32(&bytes[word * 4], patched);
                }
            }
        }

    out.entry = kBase;
    out.stackSize = 0x4000;
    LoadResult result;
    if (extended)
    {
        std::vector<uint8_t> smdh;
        const uint32_t smdhSize = U32(h + 0x24), fsOffset = U32(h + 0x28);
        if (smdhSize && smdhSize <= 0x10000 && ReadBytes(file, U32(h + 0x20), smdhSize, smdh)) ReadNames(smdh, out);
        if (fsOffset && fsOffset < file.Size())
        {
            out.romFs = { fsOffset, file.Size() - fsOffset };
            const FileTable table = ReadFileTable(file, out);
            if (table == FileTable::FilesMissing) return Damaged("some of the program's files are missing");
            if (table == FileTable::Unreadable) result.warnings.push_back("the list of the program's files couldn't be read");
        }
        else if (fsOffset) result.warnings.push_back("the program's files are missing");
    }
    return result;
}
}   // namespace

FileSource::FileSource(const std::filesystem::path& path) : m_file(path, std::ios::binary)
{
    std::error_code error;
    m_size = std::filesystem::file_size(path, error);
    m_open = m_file.is_open() && !error;
    if (!m_open) m_size = 0;
}
bool FileSource::Read(uint64_t offset, void* to, size_t size)
{
    if (offset > m_size || size > m_size - offset) return false;
    m_file.clear();
    m_file.seekg((std::streamoff)offset);
    m_file.read((char*)to, (std::streamsize)size);
    return (size_t)m_file.gcount() == size;
}

FileKind Identify(ByteSource& file)
{
    uint8_t h[0x104];
    if (file.Read(0, h, 4) && Is(h, "3DSX")) return FileKind::Homebrew;
    if (!file.Read(0, h, sizeof h)) return FileKind::Unknown;
    if (Is(h + 0x100, "NCSD")) return FileKind::CardImage;
    if (Is(h + 0x100, "NCCH")) return FileKind::Program;
    // a package has no magic: its header's size, type and version, and the size of its first part
    if (U32(h) == 0x2020 && U32(h + 4) == 0 && U32(h + 8) == 0xA00) return FileKind::Package;
    return FileKind::Unknown;
}

LoadResult Load(ByteSource& file, Program& out)
{
    out = Program();
    out.kind = Identify(file);
    switch (out.kind)
    {
    case FileKind::Homebrew: return LoadHomebrew(file, out);
    case FileKind::Program: return LoadProgram(file, 0, out);
    case FileKind::Package:
        return Fail(LoadStatus::Package, "This is an installable package (CIA), which RecompArch can't read. It takes decrypted "
                                         ".3ds, .cci and .cxi files made from games you own.");
    case FileKind::CardImage:
    {
        uint8_t h[0x200];
        if (!file.Read(0, h, sizeof h)) return Damaged("its header is cut short");
        if (h[0x18E] > 8) return Damaged("its header has an impossible unit size");
        const uint64_t unit = 0x200ull << h[0x18E];
        // The first partition is the game. The others (manual, Download Play, system updates) are
        // never opened: system files are not this program's business.
        const uint32_t offset = U32(h + 0x120), size = U32(h + 0x124);
        if (size == 0) return Fail(LoadStatus::NoProgram, "This 3DS card image has no game in it.");
        return LoadProgram(file, offset * unit, out);
    }
    default: return Fail(LoadStatus::NotA3dsFile, "This isn't a Nintendo 3DS game file.");
    }
}

bool DecompressCode(const std::vector<uint8_t>& in, std::vector<uint8_t>& out)
{
    // The last eight bytes: how much of the end is compressed (24 bits) and how long this footer is
    // (8 bits), then by how much the result is bigger. Everything runs from the end to the start,
    // which lets the console unpack the code on top of itself.
    if (in.size() < 8) return false;
    const uint8_t* footer = in.data() + in.size() - 8;
    const uint32_t compressed = U32(footer) & 0xFFFFFF, footerSize = footer[3], grows = U32(footer + 4);
    if (footerSize < 8 || footerSize > compressed || compressed > in.size() || grows > kMaxCode) return false;
    // Two bytes become 18 at most, and every eight such pairs take a byte more: never nine times as much
    if ((uint64_t)compressed + grows > 9ull * (compressed - footerSize)) return false;
    out.assign(in.size() + grows, 0);
    const size_t start = in.size() - compressed;   // before this: stored as it is
    std::copy(in.begin(), in.begin() + (ptrdiff_t)start, out.begin());
    size_t from = in.size() - footerSize, to = out.size();
    while (from > start)
    {
        uint8_t kinds = in[--from];
        for (int i = 0; i < 8 && from > start; i++, kinds = (uint8_t)(kinds << 1))
        {
            if (!(kinds & 0x80))
            {
                if (to <= start) return false;
                out[--to] = in[--from];
                continue;
            }
            if (from < start + 2) return false;
            from -= 2;
            const uint32_t pair = U16(&in[from]), length = (pair >> 12) + 3, distance = (pair & 0xFFF) + 3;
            if (to < start + length || to - 1 + distance >= out.size()) return false;
            for (uint32_t n = 0; n < length; n++, to--) out[to - 1] = out[to - 1 + distance];
        }
    }
    return to == start;
}
}   // namespace n3ds
