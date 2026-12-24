// SPDX-License-Identifier: GPL-3.0-or-later
//
// The layouts: the ELF standard (32-bit, little-endian, MIPS) and, for the I/O processor's modules,
// facts documented by the freely licensed PS2SDK (no code was taken).
#include "ps2_elf.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace ps2
{
namespace
{
// Reads numbers out of a file without ever leaving it: outside there are only zeros.
class Reader
{
public:
    explicit Reader(Bytes b) : b_(b) {}
    bool Has(uint64_t at, uint64_t size) const { return at <= b_.size() && size <= b_.size() - at; }
    uint16_t U16(uint64_t at) const { return (uint16_t)Little(at, 2); }
    uint32_t U32(uint64_t at) const { return Little(at, 4); }
    Bytes Part(uint64_t at, uint64_t size) const
    {
        return Has(at, size) ? b_.subspan((size_t)at, (size_t)size) : Bytes{};
    }

private:
    uint32_t Little(uint64_t at, uint32_t size) const
    {
        uint32_t v = 0;
        if (Has(at, size))
            for (uint32_t n = 0; n < size; n++)
                v |= (uint32_t)b_[(size_t)at + n] << (n * 8);
        return v;
    }
    Bytes b_;
};
void Put32(std::vector<uint8_t>& v, uint32_t at, uint32_t x)
{
    for (uint32_t n = 0; n < 4; n++)
        v[at + n] = (uint8_t)(x >> (n * 8));
}
std::string Name(Bytes b) // up to the first zero, printable letters only
{
    std::string s;
    for (uint8_t c : b)
    {
        if (c == 0)
            break;
        s += c >= 0x20 && c < 0x7F ? (char)c : '?';
    }
    return s;
}

struct Header
{
    uint16_t type;
    uint32_t entry, phoff, shoff;
    uint16_t phnum, shnum;
};
bool ReadHeader(const Reader& r, Bytes file, Header& h, std::string& error)
{
    static const uint8_t magic[7] = {0x7F, 'E', 'L', 'F', 1, 1, 1}; // 32-bit, little-endian, version 1
    if (file.size() < 52 || std::memcmp(file.data(), magic, 7) != 0)
        return error = "not a 32-bit little-endian ELF file", false;
    if (r.U16(18) != 8)
        return error = "an ELF file, but not for a MIPS processor", false;
    h = {r.U16(16), r.U32(24), r.U32(28), r.U32(32), r.U16(44), r.U16(48)};
    if (h.phnum && r.U16(42) != 32)
        return error = "the ELF file's program table has an unknown layout", false;
    if (h.shnum && r.U16(46) != 40)
        return error = "the ELF file's section table has an unknown layout", false;
    if (!r.Has(h.phoff, (uint64_t)h.phnum * 32) || !r.Has(h.shoff, (uint64_t)h.shnum * 40))
        return error = "the ELF file is cut off (its tables lie past its end)", false;
    return true;
}
constexpr uint32_t PT_LOAD = 1, PT_IOPMOD = 0x70000080, SHT_REL = 9;
constexpr uint32_t OFFER_MAGIC = 0x41C00000, WANT_MAGIC = 0x41E00000;
constexpr uint32_t EE_RAM = 32u << 20, IOP_RAM = 2u << 20;

// The two kinds of function table lie among the module's code: a header of 20 bytes (magic, 0,
// version, flags, name), then the entries, ended by zeros.
void ReadLibraries(Module& m)
{
    const Reader r(m.image);
    const uint32_t size = (uint32_t)m.image.size() & ~3u;
    std::vector<bool> relocated(size / 4); // by word; looked up here, a search per list would take minutes in a bad file
    for (const Reloc& x : m.relocs)
        relocated[x.offset / 4] = true;
    for (uint32_t at = 0; at + 20 <= size; at += 4)
    {
        const uint32_t magic = r.U32(at);
        if ((magic != OFFER_MAGIC && magic != WANT_MAGIC) || r.U32(at + 4) != 0)
            continue;
        Library lib;
        lib.table = at;
        lib.version = r.U16(at + 8);
        lib.name = Name(r.Part(at + 12, 8));
        uint32_t p = at + 20;
        if (magic == WANT_MAGIC)
        {
            // each: jr ra; li zero, number. The loader turns the first into a jump to the function.
            for (; p + 8 <= size && r.U32(p) == 0x03E00008 && r.U32(p + 4) >> 16 == 0x2400; p += 8)
                lib.functions.push_back({r.U32(p + 4) & 0xFFFF, p});
            m.wants.push_back(std::move(lib));
        }
        else
        {
            for (uint32_t number = 0; p + 4 <= size; p += 4, number++)
            {
                const uint32_t f = r.U32(p);
                // A zero ends the list, unless a relocation lies on it: that is a function at offset 0.
                if (f == 0 && !relocated[p / 4])
                    break;
                lib.functions.push_back({number, f});
            }
            m.offers.push_back(std::move(lib));
        }
        at = p - 4; // go on after it
    }
}

bool ReadRelocs(const Reader& file, uint32_t offset, uint32_t bytes, Module& out, std::string& error)
{
    const Reader image(out.image);
    if (bytes / 8 > out.image.size() / 4 - out.relocs.size()) // (each changes a word of its own)
        return error = "the module has more relocations than words of code and data", false;
    std::vector<size_t> highs; // waiting for their lower half
    uint32_t last_high = 0;    // the last one's value: several Lows may share a High
    bool have_high = false;
    for (uint32_t k = 0; k + 8 <= bytes; k += 8)
    {
        const uint32_t at = file.U32((uint64_t)offset + k), kind = file.U32((uint64_t)offset + k + 4) & 0xFF;
        if (kind == 0)
            continue;
        if ((at & 3) || !image.Has(at, 4))
            return error = "a relocation lies outside the module", false;
        const uint32_t word = image.U32(at);
        switch (kind)
        {
        case 2:
            out.relocs.push_back({at, RelocKind::Word, word});
            break;
        case 4:
            out.relocs.push_back({at, RelocKind::Jump, (word & 0x03FFFFFF) << 2});
            break;
        case 5:
            highs.push_back(out.relocs.size());
            last_high = word << 16;
            have_high = true;
            out.relocs.push_back({at, RelocKind::High, 0});
            break;
        case 6:
        {
            const uint32_t low = (uint32_t)(int32_t)(int16_t)(word & 0xFFFF);
            for (size_t x : highs)
                out.relocs[x].target = (image.U32(out.relocs[x].offset) << 16) + low;
            highs.clear();
            out.relocs.push_back({at, RelocKind::Low, (have_high ? last_high : 0) + low});
            break;
        }
        default:
            return error = "the module uses relocation kind " + std::to_string(kind) + ", unknown for I/O modules", false;
        }
    }
    if (!highs.empty())
        return error = "a relocation of an upper address half has no lower half", false;
    return true;
}
} // namespace

bool ReadProgram(Bytes file, Program& out, std::string& error)
{
    out = {};
    const Reader r(file);
    Header h{};
    if (!ReadHeader(r, file, h, error))
        return false;
    if (h.type != 2)
        return error = "not a program for the main processor (ELF type " + std::to_string(h.type) + ")", false;
    uint64_t bytes = 0; // of all parts: many may name the same place in the file
    for (uint32_t n = 0; n < h.phnum; n++)
    {
        const uint64_t p = (uint64_t)h.phoff + n * 32;
        const uint32_t offset = r.U32(p + 4), address = r.U32(p + 8), in_file = r.U32(p + 16), in_memory = r.U32(p + 20);
        if (r.U32(p) != PT_LOAD || in_memory == 0)
            continue;
        if (in_file > in_memory || !r.Has(offset, in_file))
            return error = "part " + std::to_string(n) + " of the program lies past the end of the file", false;
        const bool scratchpad = address >> 28 == 7;
        const uint32_t where = address & (scratchpad || address >> 28 == 3 ? 0x0FFFFFFF : 0x1FFFFFFF); // (0x3...: RAM too)
        const uint32_t room = scratchpad ? 16u << 10 : EE_RAM;
        if (where >= room || in_memory > room - where)
            return error = "part " + std::to_string(n) + " of the program doesn't fit the console's memory", false;
        if ((bytes += in_file) > EE_RAM + (16u << 10))
            return error = "the parts of the program together are bigger than the console's memory", false;
        out.segments.push_back({address, r.Part(offset, in_file), in_memory, (r.U32(p + 24) & 1) != 0});
    }
    if (out.segments.empty())
        return error = "the program is empty", false;
    out.entry = h.entry;
    const bool inside = std::any_of(out.segments.begin(), out.segments.end(), [&](const Segment& s) {
        return h.entry - s.address < s.data.size();
    });
    if ((h.entry & 3) || !inside)
        return error = "the program's start address lies outside it", false;
    return true;
}

bool ReadModule(Bytes file, Module& out, std::string& error)
{
    out = {};
    const Reader r(file);
    Header h{};
    if (!ReadHeader(r, file, h, error))
        return false;
    if (h.type != 0xFF80 && h.type != 0xFF81)
        return error = "not a module for the I/O processor (ELF type " + std::to_string(h.type) + ")", false;
    bool loaded = false, described = false;
    uint32_t info = ~0u; // where the module's name and version lie (its header's first word)
    for (uint32_t n = 0; n < h.phnum; n++)
    {
        const uint64_t p = (uint64_t)h.phoff + n * 32;
        const uint32_t type = r.U32(p), offset = r.U32(p + 4), address = r.U32(p + 8), in_file = r.U32(p + 16),
                       in_memory = r.U32(p + 20);
        if (type == PT_LOAD)
        {
            if (loaded || address != 0)
                return error = "the module has more than one part to load", false;
            if (in_file > in_memory || in_memory > IOP_RAM || !r.Has(offset, in_file))
                return error = "the module's code is cut off or doesn't fit the I/O memory", false;
            const Bytes part = r.Part(offset, in_file);
            out.image.assign(part.begin(), part.end());
            out.bss_size = in_memory - in_file;
            loaded = true;
        }
        else if (type == PT_IOPMOD)
        {
            if (!r.Has(offset, 26))
                return error = "the module's own header is cut off", false;
            info = r.U32(offset);
            out.entry = r.U32((uint64_t)offset + 4);
            out.gp = r.U32((uint64_t)offset + 8);
            out.text_size = r.U32((uint64_t)offset + 12);
            out.data_size = r.U32((uint64_t)offset + 16);
            out.version = r.U16((uint64_t)offset + 24);
            if (in_file > 26)
                out.name = Name(r.Part((uint64_t)offset + 26, in_file - 26));
            described = true;
        }
    }
    if (!loaded || !described)
        return error = "the module lacks its code or its header", false;
    // PS2SDK's modules leave the header's name empty: their first header word points at a pair (address of the name, version) in the code.
    if (const Reader image(out.image); out.name.empty() && image.Has(info, 8))
        if (const uint32_t at = image.U32(info); image.Has(at, 1))
            out.name = Name(image.Part(at, std::min<uint64_t>(64, out.image.size() - at)));
    uint64_t lists = 0; // bytes of relocation lists: many sections may name the same one
    for (uint32_t n = 0; n < h.shnum; n++)
    {
        const uint64_t s = (uint64_t)h.shoff + n * 40;
        if (r.U32(s + 4) != SHT_REL)
            continue;
        const uint32_t offset = r.U32(s + 16), bytes = r.U32(s + 20);
        if (!r.Has(offset, bytes))
            return error = "the module's relocation list is cut off", false;
        if ((lists += bytes) > file.size())
            return error = "the module's relocation lists together are bigger than its file", false;
        if (!ReadRelocs(r, offset, bytes, out, error))
            return false;
    }
    ReadLibraries(out);
    return true;
}

std::vector<uint8_t> PlaceModule(const Module& m, uint32_t base)
{
    std::vector<uint8_t> v = m.image;
    const Reader image(m.image);
    for (const Reloc& x : m.relocs)
    {
        const uint32_t word = image.U32(x.offset), address = x.target + base;
        switch (x.kind)
        {
        case RelocKind::Word:
            Put32(v, x.offset, address);
            break;
        case RelocKind::Jump:
            Put32(v, x.offset, (word & 0xFC000000) | (address >> 2 & 0x03FFFFFF));
            break;
        case RelocKind::High: // the lower half is added as a signed number: round up when it is negative
            Put32(v, x.offset, (word & 0xFFFF0000) | ((address + 0x8000) >> 16));
            break;
        case RelocKind::Low:
            Put32(v, x.offset, (word & 0xFFFF0000) | (address & 0xFFFF));
            break;
        }
    }
    v.resize(v.size() + m.bss_size);
    return v;
}

bool ReadModuleArchive(Bytes file, std::vector<ArchiveFile>& out, std::string& error)
{
    // A directory of 16-byte entries (name, size of extra information, size) that begins with the
    // entry "RESET". The files follow each other from the start of the archive in the same order, each
    // on a multiple of 16; the directory is one of them.
    out.clear();
    const Reader r(file);
    uint64_t dir = 0;
    while (r.Has(dir, 16) && std::memcmp(file.data() + dir, "RESET\0\0\0\0\0", 10) != 0)
        dir += 16;
    if (!r.Has(dir, 16))
        return error = "not an archive of I/O modules (no RESET entry)", false;
    uint64_t at = 0;
    for (uint64_t e = dir;; e += 16)
    {
        if (!r.Has(e, 16))
            return error = "the archive's directory is cut off", false;
        const std::string name = Name(r.Part(e, 10));
        if (name.empty())
            return true;
        const uint32_t size = r.U32(e + 12);
        if (!r.Has(at, size))
            return error = "the archive's file " + name + " is cut off", false;
        out.push_back({name, r.Part(at, size)});
        at += ((uint64_t)size + 15) & ~15ull;
    }
}

BootInfo ReadSystemCnf(std::string_view text)
{
    BootInfo info;
    auto trim = [](std::string_view s) {
        while (!s.empty() && (uint8_t)s.front() <= ' ')
            s.remove_prefix(1);
        while (!s.empty() && (uint8_t)s.back() <= ' ')
            s.remove_suffix(1);
        return s;
    };
    while (!text.empty())
    {
        const size_t end = text.find_first_of("\r\n");
        const std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos)
            continue;
        const std::string_view value = trim(line.substr(eq + 1));
        std::string key;
        for (char c : trim(line.substr(0, eq)))
            key += (char)std::toupper((unsigned char)c);
        if (key == "VER")
            info.version = value;
        else if (key == "VMODE")
            info.video = value;
        else if (key == "BOOT2" || (key == "BOOT" && info.kind != DiscKind::Ps2))
        {
            info.kind = key == "BOOT2" ? DiscKind::Ps2 : DiscKind::Ps1;
            // cdrom0:\SLUS_203.12;1 (PS1: cdrom:SLUS_012.34;1, sometimes with arguments after it)
            std::string_view p = value;
            if (const size_t colon = p.find(':'); colon != std::string_view::npos)
                p.remove_prefix(colon + 1);
            while (!p.empty() && (p.front() == '\\' || p.front() == '/'))
                p.remove_prefix(1);
            p = p.substr(0, p.find_first_of("; \t"));
            info.path.clear();
            for (char c : p)
                info.path += c == '\\' ? '/' : (char)std::toupper((unsigned char)c);
        }
    }
    // SLUS_203.12 -> SLUS-20312
    const std::string file = info.path.substr(info.path.rfind('/') + 1);
    std::string id;
    for (char c : file)
        if (c == '_')
            id += '-';
        else if (c != '.')
            id += c;
    const auto letter = [](char c) { return c >= 'A' && c <= 'Z'; };
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    if (id.size() == 10 && id[4] == '-' && std::all_of(id.begin(), id.begin() + 4, letter) &&
        std::all_of(id.begin() + 5, id.end(), digit))
        info.game_id = id;
    return info;
}
} // namespace ps2
