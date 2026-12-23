// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch. start.cpp: what holds when a program's first instruction runs (unit DCB1).
// Written from the behaviour note cleanroom-impl/dreamcast-dcb1/NOTE.md and its ANSWERS.md, and from nothing else.
// Numbers in brackets are the note's; R and a number is a row of the second round of answers,
// F and a word or number one of the fourth.
#include "dreamcast/dc_bios.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <optional>
#include <string_view>
#include <vector>

namespace
{
constexpr uint32_t kSectorBytes = 2048;

// ---- the memory map (1.1 to 1.4)
constexpr uint32_t kBootArea = 0x8C008000;
constexpr uint32_t kBootSectors = 16;
constexpr uint32_t kProgram = 0x8C010000;
constexpr uint32_t kMemoryEnd = 0x8D000000;
constexpr uint32_t kProgramRoom = kMemoryEnd - kProgram;    // all of it is the program's (F-size)

// ---- values nobody has measured yet; a tester may replace each of them here (6.2, 6.5, 6.8, 6.10)
constexpr uint32_t kStackPointer = 0x8C00FFF0;              // below the program, whatever its size: the boot area has done its work (F-R15)
constexpr uint32_t kStatusRegister = 0x400000F0;            // privileged, all interrupts masked
constexpr uint32_t kFloatingPointStatus = 0x00040001;

// ---- the call entries (2.2, 2.3), in the order of call_address. The further disc entry (2.4) stays 0
constexpr std::array<uint32_t, DC_CALL_COUNT> kEntries = { 0x8C0000B0, 0x8C0000B4, 0x8C0000B8, 0x8C0000BC, 0x8C0000E0 };

// ---- the file system (section 4)
constexpr uint32_t kFirstDescriptor = 16;
constexpr uint32_t kMostDescriptors = 64;                   // more than this is no list but rubbish
constexpr uint32_t kRootRecordAt = 156, kRecordHead = 33, kShortestRecord = 34;
constexpr uint32_t kFileNameAt = 0x60, kFileNameBytes = 16;

using Sector = std::array<uint8_t, kSectorBytes>;

uint32_t word(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

uint64_t sectorsFor(uint64_t bytes) { return (bytes + kSectorBytes - 1) / kSectorBytes; }

struct Extent                                               // a run of sectors, counted from the start of the disc
{
    uint64_t first = 0, count = 0;
    bool holds(const Extent& other) const { return other.first >= first && other.first + other.count <= first + count; }
};

struct Record                                               // what we need of a directory record
{
    uint64_t firstSector = 0;                               // where the data begins, behind an extended attribute record (4.7)
    uint32_t bytes = 0;
    bool directory = false;
    bool inPieces = false;                                  // more records follow, or gaps lie between its blocks (R4)
    std::string_view name;
};

// `at` .. `at + room` is all that may be looked at. Nothing: the record contradicts itself (8.3).
std::optional<Record> parseRecord(const uint8_t* at, uint32_t room)
{
    if (room < kShortestRecord) return std::nullopt;
    const uint32_t length = at[0], nameLength = at[32];
    if (length < kShortestRecord || length > room || nameLength > length - kRecordHead) return std::nullopt;
    Record r;
    r.firstSector = uint64_t(word(at + 2)) + at[1];
    r.bytes = word(at + 10);
    r.directory = (at[25] & 2) != 0;
    r.inPieces = (at[25] & 128) != 0 || at[26] != 0 || at[27] != 0;
    r.name = std::string_view(reinterpret_cast<const char*>(at + kRecordHead), nameLength);
    return r;
}

// What is compared of a file's name: neither its version (4.9) nor the dot of a name without an extension (R3)
std::string_view plainName(std::string_view name)
{
    name = name.substr(0, name.find(';'));
    if (!name.empty() && name.back() == '.') name.remove_suffix(1);
    return name;
}

bool sameName(std::string_view a, std::string_view b)
{
    const auto capital = [](char c) { return c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c; };
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [&](char x, char y) { return capital(x) == capital(y); });
}

class DiscStart
{
public:
    explicit DiscStart(const DcBiosHost* host) : host_(host), boot_(kBootSectors * kSectorBytes) {}
    int run();
    const char* ownLine() const { return ownLine_; }        // for the log, when the reason alone would say too little

private:
    int pickTracks();
    bool onDataTrack(const Extent& e) const;
    int findRootDirectory(Record& root);
    int findFile(const Record& root, std::string_view wanted, Record& file);
    int loadFile(const Record& file);
    bool read(uint64_t sector, uint32_t count, uint8_t* out) { return host_->disc_read(host_->m, uint32_t(sector), count, out) != 0; }

    const DcBiosHost* host_;
    Extent track_;                                          // the one to start from
    std::vector<Extent> dataTracks_;                        // all of the high density area; blocks may lie in any of them (R1)
    const char* ownLine_ = nullptr;
    std::vector<uint8_t> boot_;
};

int DiscStart::pickTracks()
{
    switch (host_->disc_kind(host_->m))
    {
    case DC_DISC_GDROM: break;
    case DC_DISC_SOUND: return DC_START_NO_DATA_TRACK;
    case DC_DISC_CD:
    case DC_DISC_CD_XA: return DC_START_ORDINARY_CD;        // 3.6: the order of its pieces isn't known
    default: return DC_START_NO_DISC;
    }

    std::array<DcTrack, 99> tracks{};
    const int count = std::min(host_->disc_tracks(host_->m, tracks.data(), int(tracks.size())), int(tracks.size()));
    if (count <= 0) return DC_START_NO_DISC;

    // Sector numbers handed to the machine are 32 bits wide; a track that goes beyond them isn't one
    const auto reachable = [](const Extent& e) { return e.first + e.count <= UINT32_MAX; };
    const DcTrack* from = nullptr;
    for (int i = 0; i < count; ++i)
    {
        const DcTrack& t = tracks[size_t(i)];
        if (t.audio || t.area != 1) continue;               // a data track of the ordinary part is no place to start from (F6)
        if (!from || t.number < from->number) from = &t;
        if (const Extent e{ t.start, t.sectors }; reachable(e)) dataTracks_.push_back(e);
    }
    // The first data track of the high density area holds the descriptors and the boot area (R1a, R1b)
    if (!from) return DC_START_NO_DATA_TRACK;
    track_ = { from->start, from->sectors };
    return track_.count < kBootSectors || !reachable(track_) ? DC_START_DAMAGED : DC_START_OK;
}

bool DiscStart::onDataTrack(const Extent& e) const          // whole, and in a single one (R1c)
{
    return std::any_of(dataTracks_.begin(), dataTracks_.end(), [&](const Extent& t) { return t.holds(e); });
}

int DiscStart::findRootDirectory(Record& root)
{
    Sector s;
    for (uint32_t i = 0; i < kMostDescriptors; ++i)
    {
        const uint64_t at = track_.first + kFirstDescriptor + i;
        if (!track_.holds({ at, 1 })) break;
        if (!read(at, 1, s.data())) return DC_START_READ_FAILED;
        if (std::memcmp(s.data() + 1, "CD001", 5) != 0 || s[0] == 255) break;
        if (s[0] != 1) continue;
        if ((s[128] | s[129] << 8) != int(kSectorBytes)) break;
        const auto record = parseRecord(s.data() + kRootRecordAt, kShortestRecord);
        if (!record) return DC_START_DAMAGED;
        root = *record;
        root.name = {};                                     // it points into `s`
        return DC_START_OK;
    }
    return DC_START_NOT_A_FILE_SYSTEM;
}

int DiscStart::findFile(const Record& root, std::string_view wanted, Record& file)
{
    const uint64_t sectors = sectorsFor(root.bytes);
    if (!onDataTrack({ root.firstSector, sectors })) return DC_START_DAMAGED;
    Sector s;
    for (uint64_t i = 0; i < sectors; ++i)
    {
        if (!read(root.firstSector + i, 1, s.data())) return DC_START_READ_FAILED;
        const uint32_t used = uint32_t(std::min<uint64_t>(kSectorBytes, root.bytes - i * kSectorBytes));
        for (uint32_t at = 0; at < used && s[at] != 0; at += s[at])     // a sound record is 34 bytes or more, so this ends
        {
            const auto record = parseRecord(s.data() + at, used - at);
            if (!record) return DC_START_DAMAGED;
            if (record->directory || !sameName(plainName(record->name), wanted)) continue;
            if (record->inPieces)
            {
                ownLine_ = "start: not started, the program's file is split over several records or has gaps, which is not available";
                return DC_START_DAMAGED;
            }
            file = *record;
            file.name = {};
            return DC_START_OK;
        }
    }
    return DC_START_NO_SUCH_FILE;
}

int DiscStart::loadFile(const Record& file)
{
    if (file.bytes == 0) return DC_START_EMPTY;
    if (file.bytes > kProgramRoom) return DC_START_TOO_LARGE;
    if (!onDataTrack({ file.firstSector, sectorsFor(file.bytes) })) return DC_START_DAMAGED;

    uint8_t* const program = host_->ram(host_->m, kProgram, file.bytes);
    uint8_t* const boot = host_->ram(host_->m, kBootArea, uint32_t(boot_.size()));
    if (!program || !boot) return DC_START_TOO_LARGE;

    // The last sector takes a detour, so that nothing behind the file's end is written
    const uint32_t whole = file.bytes / kSectorBytes, rest = file.bytes % kSectorBytes;
    Sector last;
    if (rest && !read(file.firstSector + whole, 1, last.data())) return DC_START_READ_FAILED;
    if (whole && !read(file.firstSector, whole, program)) return DC_START_READ_FAILED;
    if (rest) std::memcpy(program + size_t(whole) * kSectorBytes, last.data(), rest);
    std::memcpy(boot, boot_.data(), boot_.size());
    return DC_START_OK;
}

int DiscStart::run()
{
    if (const int why = pickTracks()) return why;
    if (!read(track_.first, kBootSectors, boot_.data())) return DC_START_READ_FAILED;

    std::string_view wanted(reinterpret_cast<const char*>(boot_.data() + kFileNameAt), kFileNameBytes);
    while (!wanted.empty() && wanted.back() == ' ') wanted.remove_suffix(1);
    wanted = plainName(wanted);
    if (wanted.empty()) return DC_START_NO_SUCH_FILE;

    Record root, file;
    if (const int why = findRootDirectory(root)) return why;
    if (const int why = findFile(root, wanted, file)) return why;
    return loadFile(file);
}

int startPlain(const DcBiosHost* host, const DcBiosProgram& program)
{
    if (!program.bytes || program.size == 0) return DC_START_EMPTY;
    if (program.size > kProgramRoom) return DC_START_TOO_LARGE;
    uint8_t* const to = host->ram(host->m, kProgram, program.size);
    if (!to) return DC_START_TOO_LARGE;
    std::memcpy(to, program.bytes, program.size);
    return DC_START_OK;
}

const char* reason(int why)
{
    switch (why)
    {
    case DC_START_NO_DISC: return "start: not started, there is no disc";
    case DC_START_NO_DATA_TRACK: return "start: not started, the disc has no data track to start from (on a GD-ROM: none in the high density area)";
    case DC_START_READ_FAILED: return "start: not started, a sector can't be read";
    case DC_START_NOT_A_FILE_SYSTEM: return "start: not started, no file system with 2048-byte blocks on the track";
    case DC_START_NO_SUCH_FILE: return "start: not started, the file named in the boot area isn't on the disc";
    case DC_START_EMPTY: return "start: not started, the program is empty";
    case DC_START_TOO_LARGE: return "start: not started, the program doesn't fit into main memory";
    case DC_START_DAMAGED: return "start: not started, the disc's file system contradicts itself";
    case DC_START_ORDINARY_CD: return "start: not started, programs on ordinary CDs are not available yet";
    default: return "start: not started";
    }
}
} // namespace

extern "C" void DcBiosStart_Entries(const DcBiosHost* host)
{
    for (size_t i = 0; i < kEntries.size(); ++i)
    {
        uint8_t* const entry = host->ram(host->m, kEntries[i], 4);
        if (!entry) continue;
        for (int b = 0; b < 4; ++b) entry[b] = uint8_t(host->call_address[i] >> (8 * b));
    }
}

extern "C" int DcBiosStart_Run(const DcBiosHost* host, const DcBiosProgram* program, DcBiosRegs* regs)
{
    const char* line = nullptr;
    int why;
    if (program) why = startPlain(host, *program);
    else
    {
        DiscStart disc(host);
        why = disc.run();
        line = disc.ownLine();
    }
    if (why != DC_START_OK)
    {
        host->log(host->m, line ? line : reason(why));
        return why;
    }
    DcBiosStart_Entries(host);

    *regs = DcBiosRegs{};                                   // R0 to R14 are zero (6.13)
    regs->r[15] = kStackPointer;
    regs->pr = host->end_address;
    regs->pc = kProgram;
    regs->sr = kStatusRegister;
    regs->vbr = host->vector_base;
    regs->fpscr = kFloatingPointStatus;
    return DC_START_OK;
}
