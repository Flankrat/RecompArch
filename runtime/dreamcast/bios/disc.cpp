// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch. disc.cpp: the disc calls and the miscellaneous group (unit DCB2).
// Written from the behaviour note cleanroom-impl/dreamcast-dcb2/NOTE.md and its ANSWERS.md, and from nothing else.
// Numbers in brackets are the note's; R and a number is a row of the second or third round of
// answers, F and a word one of the fourth, S and a number a rule of the sixth, E and a number one of the eighth or ninth.
//
// The drive has one job at a time. Only call 2 moves it on; its outcome waits in a small ring until call 1 asks.
#include "dreamcast/dc_bios.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <new>

namespace
{
constexpr uint32_t kFailed = 0xFFFFFFFF;                    // -1
constexpr uint32_t kMainMemoryBytes = 16u << 20;
constexpr uint32_t kLeadIn = 150;                           // program's sector number = the machine's + 150 (7.1)
constexpr uint32_t kDataBytes = 2048, kWholeBytes = 2352;
constexpr uint32_t kToTheEnd = 0x1FF;                       // a stream's number of sectors (8.2)
constexpr uint32_t kTableWords = 102;
constexpr uint32_t kPatience = 100000;                      // so many questions about a piece without a call 2 are nothing special (R6)

enum Group : uint32_t { kDiscGroup = 0, kLastProgramGroup = 7, kMiscellaneous = 0xFFFFFFFF };

enum Number : uint32_t                                      // the requests that are known (section 6)
{
    kRead = 16, kReadDma = 17, kTable = 19, kPlayTracks = 20, kPlaySectors = 21, kPause = 22, kGoOn = 23, kPrepare = 24,
    kStreamDma = 28, kNothing = 29, kStopTurning = 33, kBesideSound = 34, kStream = 37
};

enum Answer : uint32_t { kUnknownId = 0, kWorking = 1, kDone = 2, kStreamOpen = 3 };        // of call 1; -1 is kFailed
enum Fault : uint32_t { kNoFault = 0, kNoDisc = 2 };        // the only error numbers with a meaning that can happen here

uint32_t getWord(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
void putWord(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i)); }

// The program's memory. The physical, the cached and the uncached spelling of an address mean the same place (6.9);
// anything else is left for `ram` to judge. No size gets there that memory couldn't hold.
uint8_t* programMemory(const DcBiosHost* host, uint32_t address, uint64_t bytes)
{
    if (bytes == 0 || bytes > kMainMemoryBytes) return nullptr;
    const uint32_t view = address >> 29;
    if (view == 0 || view == 4 || view == 5) address = (address & 0x1FFFFFFF) | 0x80000000;
    if (address + bytes > uint64_t(1) << 32) return nullptr;
    return host->ram(host->m, address, uint32_t(bytes));
}

// How many words of parameters a request has; -1: the request isn't available
int parameterWords(uint32_t number)
{
    switch (number)
    {
    case kRead: case kReadDma: return 4;
    case kPlayTracks: case kPlaySectors: case kBesideSound: return 3;
    case kTable: case kStreamDma: case kStream: return 2;
    case kPause: case kGoOn: case kPrepare: case kNothing: case kStopTurning: return 0;
    default: return -1;
    }
}

struct TrackList
{
    std::array<DcTrack, 99> all{};
    int count = 0;

    explicit TrackList(const DcBiosHost* host)
    {
        count = std::clamp(host->disc_tracks(host->m, all.data(), int(all.size())), 0, int(all.size()));
        const auto odd = [](const DcTrack& t) { return t.number < 1 || t.number > 99; };
        count = int(std::remove_if(all.begin(), all.begin() + count, odd) - all.begin());
    }
    const DcTrack* begin() const { return all.data(); }
    const DcTrack* end() const { return all.data() + count; }
    const DcTrack* numbered(uint32_t number) const
    {
        const auto it = std::find_if(begin(), end(), [&](const DcTrack& t) { return uint32_t(t.number) == number; });
        return it == end() ? nullptr : it;
    }
    static uint64_t endOf(const DcTrack& t) { return uint64_t(t.start) + t.sectors; }
    uint64_t discEnd() const
    {
        uint64_t last = 0;
        for (const DcTrack& t : *this) last = std::max(last, endOf(t));
        return last;
    }
    bool isSound(uint32_t sector) const
    {
        return std::any_of(begin(), end(), [&](const DcTrack& t) { return t.audio && sector >= t.start && sector < endOf(t); });
    }
    // Where music begun at `sector` ends at the latest: with the last sound track before the next data track (F-play)
    uint64_t musicEnd(uint32_t sector) const
    {
        uint64_t data = UINT64_MAX, last = 0;
        for (const DcTrack& t : *this) if (!t.audio && t.start > sector) data = std::min<uint64_t>(data, t.start);
        for (const DcTrack& t : *this) if (t.audio && t.start < data) last = std::max(last, endOf(t));
        return std::min(data, last);
    }
};

struct SectorFormat { uint32_t part = 0x2000, kind = 0, bytes = kDataBytes; };

struct Outcome { uint32_t id = 0; bool good = false; uint32_t fault = kNoFault, bytes = 0; };

struct Piece                                                // of a stream, on its way to the program
{
    enum Stage { None, Asked, Moving } stage = None;
    uint32_t to = 0, bytes = 0;
    uint32_t asked = 0;                                     // calls 7 and 13 since it is due or since the last call 2 (R11)
};

struct Stream
{
    uint32_t firstSector = 0;
    uint64_t at = 0, end = 0;                               // bytes from firstSector's start
    int64_t kept = -1;                                      // which sector of the stream `keep` holds
    std::array<uint8_t, kWholeBytes> keep{};
    Piece piece;
};

struct Job
{
    enum Stage { None, Waiting, Reading, Streaming } stage = None;
    uint32_t id = 0, number = 0;
    bool haveParameters = false;
    std::array<uint32_t, 4> p{};
    uint32_t sectorBytes = kDataBytes;                      // in force when it was handed in
    uint64_t readyAt = 0;
    Stream stream;
    bool byDma() const { return number == kReadDma || number == kStreamDma; }
};

struct EndFunction { uint32_t address = 0, value = 0; };
enum class DmaEnd { None, Piece, Read };                    // a transfer that has ended and that no call 5 has come for yet (S24, S28)

enum LogKind { kLogRequest, kLogDiscCall, kLogMiscCall, kLogGroup, kLogDetail, kLogKinds };
} // namespace

struct DcBiosDisc
{
    Job job;
    std::array<Outcome, 16> outcomes{};
    size_t nextOutcome = 0;
    uint32_t lastId = 0;
    SectorFormat format;
    EndFunction afterDma, afterProcessor;                   // kept for the pieces still to come
    DmaEnd waitingEnd = DmaEnd::None;                       // never a piece while afterDma has a function
    bool dmaEndUnseen = false;                              // disc_dma_done was made and no later call 2 has told the host it is seen (E40, E41)
    uint32_t askedWhileUnseen = 0;                          // calls 1 and 7 that found that mark standing, up to 2 (E43)
    std::array<uint32_t, kLastProgramGroup + 1> handlers{};
    uint64_t logged[kLogKinds] = {};                        // a bit for each number; 63 stands for all from there on

    void call(const DcBiosHost* host, DcBiosRegs& regs);

private:
    void logOnce(const DcBiosHost* host, LogKind kind, uint32_t number, const char* text);
    uint32_t notAvailable(const DcBiosHost* host, LogKind kind, uint32_t number, const char* what);
    void countAsking(const DcBiosHost* host);
    void reportDmaEnd(const DcBiosHost* host);
    void dmaEndSeen(const DcBiosHost* host);
    void askedBeforeSeen(const DcBiosHost* host);

    uint32_t miscellaneous(const DcBiosHost* host, const DcBiosRegs& in);
    uint32_t setHandler(uint32_t group, uint32_t address);
    uint32_t discCall(const DcBiosHost* host, const DcBiosRegs& in);

    uint32_t handIn(const DcBiosHost* host, uint32_t number, uint32_t parameters);
    uint32_t ask(const DcBiosHost* host, uint32_t id, uint32_t words);
    uint32_t breakOff(uint32_t id);
    void setDmaFunction(const DcBiosHost* host, EndFunction given);
    void forgetAll();
    uint32_t driveState(const DcBiosHost* host, uint32_t words);
    uint32_t sectorFormat(const DcBiosHost* host, uint32_t words);
    uint32_t movePiece(const DcBiosHost* host, uint32_t id, uint32_t words, uint32_t stream);
    uint32_t pieceState(const DcBiosHost* host, uint32_t id, uint32_t word);

    void work(const DcBiosHost* host);
    void begin(const DcBiosHost* host);
    void finish(bool good, uint32_t bytes = 0, uint32_t fault = kNoFault);
    void beginRead(const DcBiosHost* host);
    void endRead(const DcBiosHost* host);
    void beginStream(const DcBiosHost* host);
    void beginPiece(const DcBiosHost* host);
    void endPiece(const DcBiosHost* host);
    bool fetchPiece(const DcBiosHost* host, uint8_t* to);
    bool read(const DcBiosHost* host, uint64_t sector, uint64_t count, uint8_t* to) const;
    bool table(const DcBiosHost* host) const;
    bool playTracks(const DcBiosHost* host) const;
    bool playSectors(const DcBiosHost* host) const;
    bool besideSound(const DcBiosHost* host);
};

// ==== log

void DcBiosDisc::logOnce(const DcBiosHost* host, LogKind kind, uint32_t number, const char* text)
{
    const uint64_t bit = uint64_t(1) << (number < 63 ? number : 63);
    if (logged[kind] & bit) return;
    logged[kind] |= bit;
    host->log(host->m, text);
}

uint32_t DcBiosDisc::notAvailable(const DcBiosHost* host, LogKind kind, uint32_t number, const char* what)
{
    char line[96];
    std::snprintf(line, sizeof line, "bios: %s %d is not available", what, int(number));
    logOnce(host, kind, number, line);
    return kFailed;
}

// A program that only asks how a piece is doing never gets it, as nothing but call 2 moves a piece on. Say so once (R6).
// The count is the piece's own: it goes when the piece goes, and calls that do nothing for the piece don't touch it (R11)
void DcBiosDisc::countAsking(const DcBiosHost* host)
{
    Piece& piece = job.stream.piece;
    if (job.stage != Job::Streaming || piece.stage == Piece::None) return;
    if (piece.asked < kPatience) ++piece.asked;
    else logOnce(host, kLogDetail, 4, "bios: the program keeps asking for a piece of a disc stream (calls 7, 13) and never makes call 2, which would move it on");
}

// ==== the DMA-end interrupt (10.2, E37, E39 to E43)

// The only way to raise it: the host hears of the end, and the unit remembers that nobody has seen it yet (E40)
void DcBiosDisc::reportDmaEnd(const DcBiosHost* host)
{
    host->disc_dma_done(host->m);
    dmaEndUnseen = true;
}

// Only call 2 comes here, before its work and whatever that work gives, so an end raised in this very call stays for the next call 2:
// in K's order the call 1 between them must leave the interrupt to the program's handler (E41, E42). Two ends are one mark, one clearing.
// Nothing else changes (E39)
void DcBiosDisc::dmaEndSeen(const DcBiosHost* host)
{
    if (!dmaEndUnseen) return;
    dmaEndUnseen = false;
    askedWhileUnseen = 0;                                   // E43: the count belongs to the mark just dropped
    if (host->disc_dma_seen) host->disc_dma_seen(host->m);  // E37: a host may have none; the mark goes all the same
}

// Calls 1 and 7 neither clear nor drop the mark. K makes one of them before its clearing call 2; a second one is worth a line,
// once a unit, as a program waiting on them alone never gets the interrupt cleared (E43). Answers don't change
void DcBiosDisc::askedBeforeSeen(const DcBiosHost* host)
{
    if (!dmaEndUnseen || askedWhileUnseen >= 2) return;
    if (++askedWhileUnseen == 2)
        logOnce(host, kLogDetail, 8, "bios: disc calls 1 or 7 came while the end of a DMA transfer was not yet seen by a call 2 (only call 2 clears the DMA-end interrupt)");
}

// ==== sorting the calls (section 1)

void DcBiosDisc::call(const DcBiosHost* host, DcBiosRegs& regs)
{
    const uint32_t group = regs.r[6];
    if (group == kDiscGroup) regs.r[0] = discCall(host, regs);
    else if (group == kMiscellaneous) regs.r[0] = miscellaneous(host, regs);
    else if (group <= kLastProgramGroup && handlers[group]) regs.pc = handlers[group];      // everything else as it came (2.5)
    else regs.r[0] = notAvailable(host, kLogGroup, group, "call group");
}

uint32_t DcBiosDisc::miscellaneous(const DcBiosHost* host, const DcBiosRegs& in)
{
    switch (in.r[7])
    {
    case 0: host->restore_entries(host->m); return 0;       // handlers stay
    case 1: return setHandler(in.r[4], in.r[5]);
    default: return notAvailable(host, kLogMiscCall, in.r[7], "miscellaneous call");
    }
}

uint32_t DcBiosDisc::setHandler(uint32_t group, uint32_t address)
{
    if (group == kDiscGroup || group > kLastProgramGroup) return kFailed;
    if (address && handlers[group]) return kFailed;         // the old one has to go first (2.3)
    handlers[group] = address;
    return 0;
}

uint32_t DcBiosDisc::discCall(const DcBiosHost* host, const DcBiosRegs& in)
{
    const uint32_t a = in.r[4], b = in.r[5];
    switch (in.r[7])
    {
    case 0: return handIn(host, a, b);
    case 1: askedBeforeSeen(host); return ask(host, a, b);
    case 2: dmaEndSeen(host); work(host); return 0;         // E41: the look first, then the work
    case 3: forgetAll(); return 0;
    case 4: return driveState(host, a);
    case 5: setDmaFunction(host, { a, b }); return 0;
    case 6: return movePiece(host, a, b, kStreamDma);
    case 7: askedBeforeSeen(host); countAsking(host); return pieceState(host, a, b);
    case 13: countAsking(host); return pieceState(host, a, b);      // by the processor: no part in E41 or E43
    case 8: return breakOff(a);
    case 9: forgetAll(); return 0;
    case 10: return sectorFormat(host, a);
    case 11: afterProcessor = { a, b }; return 0;
    case 12: return movePiece(host, a, b, kStream);
    case 14: case 15: return 0;                             // they exist and do nothing
    default: return notAvailable(host, kLogDiscCall, in.r[7], "disc call");
    }
}

// ==== the life of a request (section 4)

uint32_t DcBiosDisc::handIn(const DcBiosHost* host, uint32_t number, uint32_t parameters)
{
    const int words = parameterWords(number);
    if (words < 0) return notAvailable(host, kLogRequest, number, "disc request");
    if (job.stage != Job::None) return 0;                   // not just now

    job = Job{};
    lastId = lastId == 0x7FFFFFFF ? 1 : lastId + 1;
    job.id = lastId;
    job.number = number;
    job.sectorBytes = format.bytes;
    job.haveParameters = words == 0;
    if (words > 0 && parameters != 0)
        if (const uint8_t* from = programMemory(host, parameters, uint64_t(words) * 4))
        {
            for (int i = 0; i < words; ++i) job.p[size_t(i)] = getWord(from + 4 * i);
            job.haveParameters = true;
        }
    job.stage = Job::Waiting;
    waitingEnd = DmaEnd::None;                              // S27
    return job.id;
}

uint32_t DcBiosDisc::ask(const DcBiosHost* host, uint32_t id, uint32_t words)
{
    uint32_t answer = kUnknownId, fault = kNoFault, bytes = 0;
    if (id != 0 && job.stage != Job::None && job.id == id)
    {
        answer = job.stage == Job::Streaming ? kStreamOpen : kWorking;
        if (job.stage == Job::Streaming) bytes = uint32_t(job.stream.at);
    }
    else if (id != 0)
    {
        for (Outcome& o : outcomes)
            if (o.id == id)
            {
                answer = o.good ? uint32_t(kDone) : kFailed;
                fault = o.fault;
                bytes = o.bytes;
                o = Outcome{};                              // told once (4.6)
                break;
            }
    }
    if (words != 0)
        if (uint8_t* to = programMemory(host, words, 16))
        {
            putWord(to, fault);
            putWord(to + 4, 0);
            putWord(to + 8, bytes);
            putWord(to + 12, 0);
        }
    return answer;
}

uint32_t DcBiosDisc::breakOff(uint32_t id)
{
    if (id == 0 || job.stage == Job::None || job.id != id) return kFailed;
    waitingEnd = DmaEnd::None;                              // S27: it can only be a piece of this very stream
    job = Job{};                                            // from now on the id is unknown, which is a good end (9a.2)
    return 0;
}

void DcBiosDisc::forgetAll()
{
    job = Job{};
    outcomes.fill(Outcome{});
    waitingEnd = DmaEnd::None;                              // S27
}

void DcBiosDisc::finish(bool good, uint32_t bytes, uint32_t fault)
{
    outcomes[nextOutcome] = { job.id, good, fault, bytes };
    nextOutcome = (nextOutcome + 1) % outcomes.size();
    job.stage = Job::None;
}

void DcBiosDisc::work(const DcBiosHost* host)
{
    Stream& s = job.stream;
    s.piece.asked = 0;                                      // R11
    // A stream is done one call 2 after the one that ended its last piece, so this stands before everything that ends pieces (S18)
    if (job.stage == Job::Streaming && s.piece.stage == Piece::None && s.at == s.end) return finish(true, uint32_t(s.at));
    if (job.stage == Job::Waiting) begin(host);
    if (job.stage == Job::Reading && host->now(host->m) >= job.readyAt) endRead(host);
    if (job.stage == Job::Streaming)
    {
        if (s.piece.stage == Piece::Asked) beginPiece(host);
        if (s.piece.stage == Piece::Moving && host->now(host->m) >= job.readyAt) endPiece(host);
    }
}

void DcBiosDisc::begin(const DcBiosHost* host)
{
    if (job.number == kNothing) return finish(true);
    if (host->disc_kind(host->m) == DC_DISC_NONE) return finish(false, 0, kNoDisc);
    if (!job.haveParameters) return finish(false);

    switch (job.number)
    {
    case kRead: case kReadDma: return beginRead(host);
    case kStream: case kStreamDma: return beginStream(host);
    case kTable: return table(host) ? finish(true, kTableWords * 4) : finish(false);
    case kPlayTracks: return finish(playTracks(host));
    case kPlaySectors: return finish(playSectors(host));
    case kBesideSound: return finish(besideSound(host));
    case kPause:
        if (host->sound_state(host->m, nullptr) == DC_SOUND_PLAYING) host->sound_pause(host->m);
        return finish(true);
    case kGoOn:
        if (host->sound_state(host->m, nullptr) == DC_SOUND_PAUSED) host->sound_resume(host->m);
        return finish(true);
    case kStopTurning:
        host->sound_stop(host->m);
        return finish(true);
    case kPrepare:
    {
        const int kind = host->disc_kind(host->m);
        format = SectorFormat{};
        format.kind = kind == DC_DISC_CD ? 1024 : kind == DC_DISC_CD_XA ? 2048 : 0;
        return finish(true);
    }
    default: return finish(false);
    }
}

// ==== reading

bool DcBiosDisc::read(const DcBiosHost* host, uint64_t sector, uint64_t count, uint8_t* to) const
{
    if (sector + count > UINT32_MAX) return false;
    const auto from = job.sectorBytes == kWholeBytes ? host->disc_read_whole : host->disc_read;
    return from(host->m, uint32_t(sector), uint32_t(count), to) != 0;
}

void DcBiosDisc::beginRead(const DcBiosHost* host)
{
    const uint32_t first = job.p[0], count = job.p[1], to = job.p[2], test = job.p[3];
    if (test != 0) logOnce(host, kLogDetail, 0, "bios: a disc read asks for the test mode (fourth word not 0); it is carried out as an ordinary read");      // R1
    if (first < kLeadIn || count == 0 || !programMemory(host, to, uint64_t(count) * job.sectorBytes)) return finish(false);
    if (uint64_t(first) - kLeadIn + count > UINT32_MAX) return finish(false);
    job.readyAt = host->now(host->m) + host->disc_ready_at(host->m, first - kLeadIn, count);
    job.stage = Job::Reading;
}

void DcBiosDisc::endRead(const DcBiosHost* host)
{
    const uint32_t bytes = job.p[1] * job.sectorBytes;      // at most main memory's size, see beginRead
    uint8_t* const to = programMemory(host, job.p[2], bytes);
    if (!to || !read(host, job.p[0] - kLeadIn, job.p[1], to))
    {
        logOnce(host, kLogDetail, 1, "bios: a disc read failed");
        return finish(false);
    }
    const bool dma = job.byDma();
    finish(true, bytes);
    if (!dma) return;
    reportDmaEnd(host);
    waitingEnd = DmaEnd::Read;                              // S28
}

// ==== streams (section 8)

void DcBiosDisc::beginStream(const DcBiosHost* host)
{
    const uint32_t first = job.p[0];
    if (first < kLeadIn) return finish(false);
    const uint64_t sector = first - kLeadIn, discEnd = TrackList(host).discEnd();
    if (sector >= discEnd) return finish(false);
    const uint64_t count = job.p[1] == kToTheEnd ? discEnd - sector : job.p[1];
    if (count == 0 || sector + count > discEnd) return finish(false);
    job.stream.firstSector = uint32_t(sector);
    job.stream.end = count * job.sectorBytes;
    job.stage = Job::Streaming;
}

uint32_t DcBiosDisc::movePiece(const DcBiosHost* host, uint32_t id, uint32_t words, uint32_t stream)
{
    if (id == 0 || job.stage != Job::Streaming || job.id != id || job.number != stream) return kFailed;
    Stream& s = job.stream;
    const uint8_t* const from = words && s.piece.stage == Piece::None ? programMemory(host, words, 8) : nullptr;
    if (!from) return kFailed;
    const uint32_t to = getWord(from), bytes = getWord(from + 4);
    if (bytes == 0 || bytes > s.end - s.at || !programMemory(host, to, bytes)) return kFailed;
    // Steps other than those of 8.4 are moved to the byte all the same, but the log should know (F-piece)
    if (job.byDma() && (to % 32 || bytes % 32))
        logOnce(host, kLogDetail, 5, "bios: a piece of a disc stream by DMA has an address or a length that isn't a multiple of 32; it is moved as asked");
    if (!job.byDma() && (to % 2 || bytes % 2))
        logOnce(host, kLogDetail, 6, "bios: a piece of a disc stream by the processor has an odd address or length; it is moved as asked");
    s.piece = { Piece::Asked, to, bytes, 0 };
    waitingEnd = DmaEnd::None;                              // S27
    return 0;
}

uint32_t DcBiosDisc::pieceState(const DcBiosHost* host, uint32_t id, uint32_t word)
{
    const Stream& s = job.stream;
    const bool open = id != 0 && job.stage == Job::Streaming && job.id == id;
    const bool moving = open && s.piece.stage != Piece::None;
    // While nothing moves: what is left of the whole stream (S16); also for a stream that is done, 0 (S19)
    const uint32_t missing = moving ? s.piece.bytes : open ? uint32_t(s.end - s.at) : 0;
    if (word != 0)
        if (uint8_t* to = programMemory(host, word, 4)) putWord(to, missing);
    return moving ? 1 : 0;
}

void DcBiosDisc::beginPiece(const DcBiosHost* host)
{
    Stream& s = job.stream;
    uint64_t first = s.at / job.sectorBytes;
    const uint64_t end = (s.at + s.piece.bytes + job.sectorBytes - 1) / job.sectorBytes;
    if (int64_t(first) == s.kept) ++first;
    const uint32_t wait = first < end ? host->disc_ready_at(host->m, uint32_t(s.firstSector + first), uint32_t(end - first)) : 0;
    job.readyAt = host->now(host->m) + wait;
    s.piece.stage = Piece::Moving;
}

// Rest of the kept sector, then whole sectors straight into memory, then a sector to keep if the piece ends inside it
bool DcBiosDisc::fetchPiece(const DcBiosHost* host, uint8_t* to)
{
    Stream& s = job.stream;
    const uint32_t size = job.sectorBytes;
    uint64_t at = s.at;
    uint32_t left = s.piece.bytes;
    while (left > 0)
    {
        const uint64_t sector = at / size;
        const uint32_t inside = uint32_t(at % size);
        uint32_t take;
        if (inside == 0 && left >= size && int64_t(sector) != s.kept)
        {
            const uint32_t whole = left / size;
            if (!read(host, s.firstSector + sector, whole, to)) return false;
            take = whole * size;
        }
        else
        {
            if (int64_t(sector) != s.kept)
            {
                s.kept = -1;
                if (!read(host, s.firstSector + sector, 1, s.keep.data())) return false;
                s.kept = int64_t(sector);
            }
            take = std::min(left, size - inside);
            std::memcpy(to, s.keep.data() + inside, take);
        }
        at += take;
        to += take;
        left -= take;
    }
    return true;
}

void DcBiosDisc::endPiece(const DcBiosHost* host)
{
    Stream& s = job.stream;
    uint8_t* const to = programMemory(host, s.piece.to, s.piece.bytes);
    if (!to || !fetchPiece(host, to))
    {
        logOnce(host, kLogDetail, 2, "bios: a piece of a disc stream can't be read");
        return finish(false, uint32_t(s.at));
    }
    s.at += s.piece.bytes;
    s.piece = Piece{};
    const auto run = [host](const EndFunction& f) { if (f.address) host->call_program(host->m, f.address, f.value); };
    if (!job.byDma())
    {
        if (s.at != s.end) run(afterProcessor);             // S20; after the last piece the program's library does it itself (S21)
        return;
    }
    reportDmaEnd(host);
    run(afterDma);                                          // S25
    waitingEnd = afterDma.address ? DmaEnd::None : DmaEnd::Piece;
}

// Call 5. A library may give its function only when a piece has ended: then it is meant for that piece and runs now, once (S24).
// Given before, it is kept for all pieces to come (S25). After a read by 17 it is meant for nothing at all (S28)
void DcBiosDisc::setDmaFunction(const DcBiosHost* host, EndFunction given)
{
    const DmaEnd end = waitingEnd;
    waitingEnd = DmaEnd::None;
    afterDma = end == DmaEnd::None ? given : EndFunction{};
    if (given.address == 0) return;
    if (end == DmaEnd::Piece) host->call_program(host->m, given.address, given.value);
    if (end == DmaEnd::Read)                                // S36: a program that sets its function here for a later stream loses it
    {
        char line[160];
        std::snprintf(line, sizeof line, "bios: the function %08X given by disc call 5 after a read by DMA (request 17) is neither run nor kept", unsigned(given.address));
        logOnce(host, kLogDetail, 7, line);
    }
}

// ==== table of contents (section 7)

bool DcBiosDisc::table(const DcBiosHost* host) const
{
    const uint32_t area = job.p[0];
    if (area > 1 || (area == 1 && host->disc_kind(host->m) != DC_DISC_GDROM)) return false;
    uint8_t* const to = programMemory(host, job.p[1], kTableWords * 4);
    if (!to) return false;

    const auto kind = [](const DcTrack& t) { return (t.audio ? 0u : 4u) << 28 | 1u << 24; };
    const auto place = [](uint64_t sector) { return uint32_t(sector + kLeadIn) & 0xFFFFFF; };

    std::array<uint32_t, kTableWords> words{};              // words of tracks that don't exist stay 0
    const DcTrack *first = nullptr, *last = nullptr;
    const TrackList tracks(host);
    for (const DcTrack& t : tracks)
    {
        if (uint32_t(t.area == 1) != area) continue;
        words[size_t(t.number - 1)] = kind(t) | place(t.start);
        if (!first || t.number < first->number) first = &t;
        if (!last || t.number > last->number) last = &t;
    }
    if (!first) return false;
    words[99] = kind(*first) | uint32_t(first->number) << 16;
    words[100] = kind(*last) | uint32_t(last->number) << 16;
    words[101] = place(TrackList::endOf(*last));
    for (size_t i = 0; i < words.size(); ++i) putWord(to + 4 * i, words[i]);
    return true;
}

// ==== sound (6.14 to 6.18, section 9)

namespace
{
bool startSound(const DcBiosHost* host, uint64_t first, uint64_t end, uint32_t repeats)
{
    if (first >= end || end > UINT32_MAX || repeats > 15) return false;
    host->sound_play(host->m, uint32_t(first), uint32_t(end), repeats == 15 ? DC_REPEAT_FOR_EVER : int(repeats));
    return true;
}
} // namespace

bool DcBiosDisc::playTracks(const DcBiosHost* host) const
{
    const uint32_t from = job.p[0], to = job.p[1];
    const TrackList tracks(host);
    const DcTrack* const first = tracks.numbered(from);
    if (to < from || !first || !first->audio) return false;
    const DcTrack* last = first;                            // the highest there is up to number `to`
    for (const DcTrack& t : tracks) if (uint32_t(t.number) <= to && t.number > last->number) last = &t;
    return startSound(host, first->start, std::min(TrackList::endOf(*last), tracks.musicEnd(first->start)), job.p[2]);
}

bool DcBiosDisc::playSectors(const DcBiosHost* host) const
{
    if (job.p[0] < kLeadIn || job.p[1] < job.p[0]) return false;
    const uint32_t first = job.p[0] - kLeadIn, last = job.p[1] - kLeadIn;
    const TrackList tracks(host);
    if (!tracks.isSound(first)) return false;
    const uint64_t end = uint64_t(last) + (tracks.isSound(last) ? 1 : 0);      // 6.16
    return startSound(host, first, std::min(end, tracks.musicEnd(first)), job.p[2]);
}

bool DcBiosDisc::besideSound(const DcBiosHost* host)
{
    const uint32_t kind = job.p[0], room = job.p[1];
    if (kind > 3 || room < 2) return false;
    uint8_t* const to = programMemory(host, job.p[2], room);
    if (!to) return false;
    logOnce(host, kLogDetail, 3, "bios: of the information beside the sound only the sound's state is available");
    switch (host->sound_state(host->m, nullptr))
    {
    case DC_SOUND_PLAYING: to[1] = 0x11; break;
    case DC_SOUND_PAUSED: to[1] = 0x12; break;
    case DC_SOUND_ENDED: to[1] = 0x13; break;
    default: to[1] = 0x15; break;
    }
    return true;
}

// ==== state of the drive and sector format (7a, 7b)

uint32_t DcBiosDisc::driveState(const DcBiosHost* host, uint32_t words)
{
    uint8_t* const to = programMemory(host, words, 8);
    if (!to) return kFailed;

    uint32_t type = 0x00;
    bool disc = true;
    switch (host->disc_kind(host->m))
    {
    case DC_DISC_SOUND: break;
    case DC_DISC_CD: type = 0x10; break;
    case DC_DISC_CD_XA: type = 0x20; break;
    case DC_DISC_GDROM: type = 0x80; break;
    default: disc = false; break;
    }

    const bool moving = job.stage == Job::Reading || (job.stage == Job::Streaming && job.stream.piece.stage == Piece::Moving);
    const int sound = disc ? host->sound_state(host->m, nullptr) : DC_SOUND_NONE;
    uint32_t state = 2;                                     // standing by
    if (!disc) state = 7;
    else if (sound == DC_SOUND_PLAYING) state = 3;
    else if (moving) state = 0;
    else if (sound == DC_SOUND_PAUSED) state = 1;
    putWord(to, state);
    putWord(to + 4, type);
    return 0;
}

uint32_t DcBiosDisc::sectorFormat(const DcBiosHost* host, uint32_t words)
{
    uint8_t* const at = programMemory(host, words, 16);
    if (!at) return kFailed;
    const uint32_t what = getWord(at);
    if (what == 1)
    {
        putWord(at + 4, format.part);
        putWord(at + 8, format.kind);
        putWord(at + 12, format.bytes);
        return 0;
    }
    const SectorFormat wanted{ getWord(at + 4), getWord(at + 8), getWord(at + 12) };
    const bool kindKnown = wanted.kind == 0 || wanted.kind == 1024 || wanted.kind == 2048;
    const bool data = wanted.part == 0x2000 && wanted.bytes == kDataBytes;
    const bool whole = wanted.part == 0x1000 && wanted.bytes == kWholeBytes && host->disc_has_whole(host->m) == 1;
    if (what != 0 || !kindKnown || (!data && !whole)) return kFailed;
    format = wanted;
    return 0;
}

// ==== the machine's side

extern "C" DcBiosDisc* DcBiosDisc_New(void) { return new (std::nothrow) DcBiosDisc; }
extern "C" void DcBiosDisc_Free(DcBiosDisc* unit) { delete unit; }
extern "C" void DcBiosDisc_Call(DcBiosDisc* unit, const DcBiosHost* host, DcBiosRegs* regs) { unit->call(host, *regs); }
