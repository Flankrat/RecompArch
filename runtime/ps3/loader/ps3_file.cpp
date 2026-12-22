// SPDX-License-Identifier: GPL-3.0-or-later
#include "ps3_file.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace ps3
{
namespace
{
constexpr uint16_t kMachinePpc64 = 21;
constexpr uint16_t kMachineSpu = 23;
constexpr uint16_t kTypeExecutable = 2;
constexpr uint16_t kTypeModule = 0xFFA4;
constexpr uint64_t kAddressEnd = uint64_t(1) << 32; // PS3 programs live below 4 GiB

uint16_t Be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t Be32(const uint8_t* p) { return uint32_t(Be16(p)) << 16 | Be16(p + 2); }
uint64_t Be64(const uint8_t* p) { return uint64_t(Be32(p)) << 32 | Be32(p + 4); }

// [offset, offset + size) lies inside [0, limit), without overflowing
bool Fits(uint64_t offset, uint64_t size, uint64_t limit) { return offset <= limit && size <= limit - offset; }

ReadResult Refuse(Refusal why, std::string message) { return { why, std::move(message) }; }
ReadResult Damaged(const char* what)
{
    return Refuse(Refusal::Damaged, std::string("This PlayStation 3 program file is damaged or incomplete: ") + what + ".");
}

bool StartsWith(const uint8_t* data, size_t size, const char* magic, size_t n)
{
    return size >= n && std::memcmp(data, magic, n) == 0;
}

// Containers the console protects. Only the name at the start is looked at.
bool IsProtected(const uint8_t* data, size_t size)
{
    return StartsWith(data, size, "SCE\0", 4)     // programs as they are on a disc
        || StartsWith(data, size, "\x7FPKG", 4)   // a downloaded package
        || StartsWith(data, size, "NPD\0", 4)     // a locked data file
        || StartsWith(data, size, "SCEUF\0\0", 7); // a system update
}

const Segment* LoadedSegmentAt(const std::vector<Segment>& segments, uint64_t address, uint64_t size)
{
    for (const Segment& s : segments)
        if (s.type == kSegmentLoad && address >= s.address && Fits(address - s.address, size, s.file_size)) return &s;
    return nullptr;
}

ReadResult ReadSegments(const uint8_t* data, size_t size, bool is64, uint64_t table, uint32_t count, uint32_t entry_size,
                        uint64_t address_end, std::vector<Segment>& out)
{
    const uint32_t need = is64 ? 56 : 32;
    if (count == 0) return Damaged("it has no segments");
    if (entry_size < need) return Damaged("its segment table has the wrong entry size");
    if (!Fits(table, uint64_t(count) * entry_size, size)) return Damaged("its segment table lies outside the file");
    for (uint32_t i = 0; i < count; i++)
    {
        const uint8_t* p = data + table + uint64_t(i) * entry_size;
        Segment s;
        s.type = Be32(p);
        if (is64)
        {
            s.flags = Be32(p + 4);
            s.file_offset = Be64(p + 8);
            s.address = Be64(p + 16);
            s.file_size = Be64(p + 32);
            s.memory_size = Be64(p + 40);
        }
        else
        {
            s.file_offset = Be32(p + 4);
            s.address = Be32(p + 8);
            s.file_size = Be32(p + 16);
            s.memory_size = Be32(p + 20);
            s.flags = Be32(p + 24);
        }
        if (s.file_size && !Fits(s.file_offset, s.file_size, size)) return Damaged("a segment lies outside the file");
        if (s.type == kSegmentLoad)
        {
            if (s.file_size > s.memory_size) return Damaged("a segment is larger in the file than in memory");
            if (!Fits(s.address, s.memory_size, address_end)) return Damaged("a segment lies outside the console's memory");
        }
        out.push_back(s);
    }
    std::vector<Segment> loaded;
    for (const Segment& s : out)
        if (s.type == kSegmentLoad && s.memory_size) loaded.push_back(s);
    if (loaded.empty()) return Damaged("nothing in it is loaded into memory");
    std::sort(loaded.begin(), loaded.end(), [](const Segment& a, const Segment& b) { return a.address < b.address; });
    for (size_t i = 1; i < loaded.size(); i++)
        if (loaded[i - 1].address + loaded[i - 1].memory_size > loaded[i].address) return Damaged("two of its segments overlap in memory");
    return {};
}

ReadResult ReadSpu(const uint8_t* data, size_t size, ProgramFile& out)
{
    if (size < 52) return Damaged("its header is cut off");
    out.kind = FileKind::SpuProgram;
    const ReadResult r = ReadSegments(data, size, false, Be32(data + 28), Be16(data + 44), Be16(data + 42), kLocalStoreSize, out.segments);
    if (!r) return r;
    out.entry = Be32(data + 24);
    if (out.entry % 4) return Damaged("its first instruction isn't at a multiple of four");
    if (!LoadedSegmentAt(out.segments, out.entry, 4)) return Damaged("its first instruction isn't in the program");
    return {};
}

ReadResult ReadPpu(const uint8_t* data, size_t size, bool module, ProgramFile& out)
{
    if (size < 64) return Damaged("its header is cut off");
    out.kind = module ? FileKind::PpuModule : FileKind::PpuProgram;
    const ReadResult r = ReadSegments(data, size, true, Be64(data + 32), Be16(data + 56), Be16(data + 54), kAddressEnd, out.segments);
    if (!r || module) return r; // a module is started through its export table, read in a later stage
    out.entry_descriptor = Be64(data + 24);
    const Segment* s = LoadedSegmentAt(out.segments, out.entry_descriptor, 8);
    if (!s) return Damaged("its start address isn't in the program");
    const uint8_t* d = data + s->file_offset + (out.entry_descriptor - s->address);
    out.entry = Be32(d);
    out.toc = Be32(d + 4);
    if (out.entry == 0 && LoadedSegmentAt(out.segments, out.entry_descriptor, 16)) // 64-bit numbers, as other systems write them
    {
        out.entry = Be32(d + 4);
        out.toc = Be32(d + 12);
    }
    const Segment* code = LoadedSegmentAt(out.segments, out.entry, 4);
    if (!code || !(code->flags & kSegmentExecute) || out.entry % 4) return Damaged("its start address doesn't lead to code");
    return {};
}
} // namespace

ReadResult ReadProgram(const uint8_t* data, size_t size, ProgramFile& out)
{
    out = {};
    if (IsProtected(data, size))
        return Refuse(Refusal::Protected, "This PlayStation 3 file is protected, and RecompArch doesn't open protected files. "
                                          "It only reads plain program files (ELF).");
    if (!StartsWith(data, size, "\x7F" "ELF", 4)) return Refuse(Refusal::NotAProgram, "This isn't a PlayStation 3 program file (ELF).");
    if (size < 20) return Damaged("its header is cut off");
    const uint8_t word_size = data[4], byte_order = data[5];
    const uint16_t type = Be16(data + 16), machine = Be16(data + 18);
    if (byte_order == 2 && word_size == 1 && machine == kMachineSpu && type == kTypeExecutable) return ReadSpu(data, size, out);
    if (byte_order == 2 && word_size == 2 && machine == kMachinePpc64 && (type == kTypeExecutable || type == kTypeModule))
        return ReadPpu(data, size, type == kTypeModule, out);
    return Refuse(Refusal::WrongMachine, "This ELF program is for another machine, not for the PlayStation 3.");
}

void LoadSpuProgram(const uint8_t* data, const ProgramFile& program, uint8_t* local_store)
{
    std::memset(local_store, 0, kLocalStoreSize);
    for (const Segment& s : program.segments)
        if (s.type == kSegmentLoad && s.file_size) std::memcpy(local_store + s.address, data + s.file_offset, size_t(s.file_size));
}

std::vector<EmbeddedSpuProgram> FindSpuPrograms(const uint8_t* data, size_t size)
{
    std::vector<EmbeddedSpuProgram> found;
    // Each part's entry takes 32 bytes, so all programs of a file together can't have more parts than this. Without
    // the limit, thousands of made-up headers that name one long table would each have it read again.
    size_t parts_left = size / 32;
    // Every multiple of four is tried: ReadProgram's checks throw out look-alikes
    for (size_t at = 0; size >= 52 && at <= size - 52;)
    {
        ProgramFile p;
        const uint8_t* const h = data + at;
        bool good = Be32(h) == 0x7F454C46 && h[4] == 1 && h[5] == 2 && Be16(h + 16) == kTypeExecutable && Be16(h + 18) == kMachineSpu;
        if (good)
        {
            const size_t parts = Be16(h + 44);
            good = parts <= parts_left;
            if (good) parts_left -= parts;
        }
        if (!good || !ReadProgram(h, size - at, p))
        {
            at += 4;
            continue;
        }
        EmbeddedSpuProgram e;
        e.offset = at;
        e.entry = p.entry;
        e.size = size_t(Be32(data + at + 28)) + size_t(Be16(data + at + 44)) * Be16(data + at + 42);
        for (const Segment& s : p.segments)
            if (s.file_size) e.size = std::max(e.size, size_t(s.file_offset + s.file_size)); // (one without bytes in the file may name any place)
        found.push_back(e);
        at += (e.size + 3) & ~size_t(3);
    }
    return found;
}
} // namespace ps3
