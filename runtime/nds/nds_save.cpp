// SPDX-License-Identifier: GPL-3.0-or-later
// nds_save.cpp: see nds_save.h
#include "nds_save.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <iterator>

namespace
{
// Commands. 0A and 0B mean one thing on the smallest chip and another on flash
constexpr uint8_t kSetStatus = 0x01, kWrite = 0x02, kRead = 0x03, kWriteOff = 0x04, kStatus = 0x05, kWriteOn = 0x06,
                  kWrite2 = 0x0A, kRead2 = 0x0B, kEraseSector = 0xD8, kErasePage = 0xDB;
constexpr size_t kSizes[] = { 512, 8 << 10, 32 << 10, 64 << 10, 128 << 10, 256 << 10, 512 << 10, 1 << 20, 8 << 20 };
constexpr uint32_t kTinySize = 512, kSmallSize = 64 << 10, kLargest = 8 << 20;
constexpr uint32_t kMost[] = { kTinySize, kSmallSize, kLargest };   // the largest chip of each kind
constexpr int kEnough = 16;                         // points for a new game's kind
constexpr size_t kMostRemembered = 8 << 20, kMostSeen = 1 << 16, kPerWrite = 64;

enum Sort : uint8_t { kSortRead = 1, kSortWrite = 2, kSortErase = 4 };

bool Reads(uint8_t c) { return c == kRead || c == kRead2; }
bool Writes(uint8_t c) { return c == kWrite || c == kWrite2; }
bool Erases(uint8_t c) { return c == kEraseSector || c == kErasePage; }
bool Several(uint8_t sorts) { return (sorts & (sorts - 1)) != 0; }

uint64_t Hash(const uint8_t* p, size_t n)   // FNV-1a, eight bytes at a time
{
    uint64_t h = 0xCBF29CE484222325ull ^ n;
    for (size_t i = 0; i < n; i += 8)
    {
        uint64_t v = 0;
        std::memcpy(&v, p + i, std::min<size_t>(8, n - i));
        h = (h ^ v) * 0x100000001B3ull;
        h ^= h >> 32;
    }
    return h;
}

// Is everything behind the first `n` bytes filler: one value, or the first part over and over?
bool FilledUp(const std::vector<uint8_t>& d, size_t n)
{
    if (d.size() <= n) return false;
    bool one = true, again = true;
    for (size_t i = n; i < d.size() && (one || again); i++) one &= d[i] == d[n], again &= d[i] == d[i % n];
    return one || again;
}

// Notes: this, the save file's hash, kind, flags, filler, the three m_against, m_behind and m_points, m_judged,
// the size a new game's contents begin with, the number of writes; each write: command, length, bytes; a hash of it all
constexpr char kMagic[8] = { 'R', 'A', 'D', 'S', 'S', 'V', '0', '2' };
constexpr size_t kHead = 8 + 8 + 6 + 3 + 3 * 4 + 4 + 4 + 4;
enum Flag : uint8_t { kFlagNew = 1, kFlagSettled = 2, kFlagSure = 4, kFlagFlash = 8, kFlagChosen = 16, kFlagOwn = 32 };

void Put(std::vector<uint8_t>& d, uint64_t v, int bytes)
{
    for (int i = 0; i < bytes; i++) d.push_back((uint8_t)(v >> (8 * i)));
}
uint64_t Get(const uint8_t* p, int bytes)
{
    uint64_t v = 0;
    for (int i = 0; i < bytes; i++) v |= (uint64_t)p[i] << (8 * i);
    return v;
}
}   // namespace

bool NdsSaveChip::KnownSize(size_t bytes) { return std::find(std::begin(kSizes), std::end(kSizes), bytes) != std::end(kSizes); }
NdsSaveChip::Kind NdsSaveChip::KindOf(size_t size) { return size <= kTinySize ? kTiny : size <= kSmallSize ? kSmall : kWide; }

NdsSaveChip::NdsSaveChip(std::vector<uint8_t> file, const std::vector<uint8_t>& notes, size_t chosen)
    : m_file(std::move(file)), m_chosen(KnownSize(chosen) ? chosen : 0)
{
    m_notesUsed = ReadNotes(notes);
    if (!m_notesUsed) LookAtFile();
    if (m_chosen)
    {
        m_kind = KindOf(m_chosen);
        m_flash = m_chosen >= 256 << 10;
    }
    // Only the player's choice says how large the chip is. A save file doesn't: one that RecompArch laid out for a new
    // game is as large as what the game had used, not as the chip, and once it is settled no notes say who wrote it.
    // Wrapping at its size would write a 64 KB game's later records over its first ones.
    // And a choice too small for what is already there (a larger save file, or a new game's writes behind the chosen
    // size) doesn't wrap either: that would write over saved bytes. The save is kept whole and simply grows
    Rebuild();
    if (m_chosen && m_file.size() <= m_chosen && m_used[m_kind] <= m_chosen) m_wrap = (uint32_t)m_chosen;
    m_written = m_continued = !m_writes.empty();
    if (m_new) m_begun = m_writes;
    if (m_chosen || m_settled) Settle();
}

void NdsSaveChip::LookAtFile()
{
    // (nothing in it: any kind of cartridge can have got such a file from a tool, there is nothing to lose)
    m_new = m_file.empty() || ((m_file[0] == 0xFF || m_file[0] == 0) && std::all_of(m_file.begin(), m_file.end(), [&](uint8_t b) { return b == m_file[0]; }));
    if (!m_file.empty()) m_kind = KindOf(m_file.size());
    if (m_new) return;
    m_settled = true;
    for (const Kind k : { kTiny, kSmall })
        if (k < m_kind && FilledUp(m_file, kMost[k])) m_couldBe[k] = true, m_settled = false;
}

std::vector<uint8_t> NdsSaveChip::Notes(const std::vector<uint8_t>& disk, bool own) const
{
    std::vector<uint8_t> d;
    if (m_full) return d;
    d.insert(d.end(), std::begin(kMagic), std::end(kMagic));
    Put(d, Hash(disk.data(), disk.size()), 8);
    d.push_back((uint8_t)m_kind);
    d.push_back((uint8_t)((m_new ? kFlagNew : 0) | (m_settled ? kFlagSettled : 0) | (m_sure ? kFlagSure : 0) | (m_flash ? kFlagFlash : 0) | (m_chosen ? kFlagChosen : 0) | (own ? kFlagOwn : 0)));
    d.push_back(m_file.empty() ? 0xFF : m_file[0]);
    d.insert(d.end(), std::begin(m_against), std::end(m_against));
    d.insert(d.end(), std::begin(m_behind), std::end(m_behind));
    for (const int p : m_points) Put(d, (uint32_t)p, 4);
    Put(d, (uint32_t)m_judged, 4);
    Put(d, m_new ? m_file.size() : 0, 4);
    Put(d, m_writes.size(), 4);
    for (const auto& [place, w] : m_writes)
    {
        d.push_back(w.command);
        Put(d, w.sent.size(), 4);
        d.insert(d.end(), w.sent.begin(), w.sent.end());
    }
    Put(d, Hash(d.data(), d.size()), 8);
    return d;
}

std::vector<uint8_t> NdsSaveChip::Alone(std::vector<uint8_t> notes)
{
    if (notes.size() < kHead + 8 || !(notes[17] & kFlagNew)) return notes;
    const uint64_t none = Hash(nullptr, 0);
    for (int i = 0; i < 8; i++) notes[8 + i] = (uint8_t)(none >> (8 * i));
    notes[17] &= (uint8_t)~kFlagOwn;
    notes.resize(notes.size() - 8);
    Put(notes, Hash(notes.data(), notes.size()), 8);
    return notes;
}

// False: not for this save (it was changed or replaced since), or damaged; then nothing has been taken over
bool NdsSaveChip::ReadNotes(const std::vector<uint8_t>& notes)
{
    const uint8_t* p = notes.data();
    if (notes.size() < kHead + 8 || std::memcmp(p, kMagic, 8) != 0) return false;
    const size_t end = notes.size() - 8;
    if (Get(p + end, 8) != Hash(p, end) || Get(p + 8, 8) != Hash(m_file.data(), m_file.size())) return false;
    const uint8_t kind = p[16], flags = p[17], filler = p[18];
    const size_t size = (size_t)Get(p + 41, 4), count = (size_t)Get(p + 45, 4);
    const bool isNew = flags & kFlagNew;
    if (kind >= kKinds || (isNew && size && !KnownSize(size)) || (!isNew && m_file.empty())) return false;
    // What the player chose holds while he chooses it. And what a game wrote upon a save it had misread
    // isn't carried over to another kind
    if (!m_chosen && (flags & kFlagChosen)) return false;
    if (m_chosen && !isNew && kind != KindOf(m_chosen)) return false;
    std::vector<Write> writes;
    size_t at = kHead;
    for (size_t i = 0; i < count; i++)
    {
        if (end - at < 5) return false;
        const size_t n = (size_t)Get(p + at + 1, 4);
        if (n > end - at - 5 || (!Writes(p[at]) && !Erases(p[at]))) return false;
        writes.push_back({ p[at], std::vector<uint8_t>(p + at + 5, p + at + 5 + n) });
        at += 5 + n;
    }
    if (at != end) return false;

    m_kind = (Kind)kind;
    m_new = isNew;
    m_settled = flags & kFlagSettled;
    m_flash = flags & kFlagFlash;
    m_notesOwn = flags & kFlagOwn;
    if (m_new) m_file.assign(size, filler);
    else if (!m_settled)
        for (const Kind k : { kTiny, kSmall }) m_couldBe[k] = k < m_kind && FilledUp(m_file, kMost[k]);
    for (Write& w : writes) Remember(std::move(w));
    m_judged = (int)Get(p + 37, 4);
    for (int k = 0; k < kKinds; k++) m_against[k] = p[19 + k], m_behind[k] = p[22 + k] != 0, m_points[k] = (int)(int32_t)Get(p + 25 + 4 * k, 4);
    // (a kind taken for right through many starts can still turn out wrong)
    for (; m_judged > 64; m_judged /= 2) for (int& points : m_points) points /= 2;
    m_sure = flags & kFlagSure;
    return true;
}

uint32_t NdsSaveChip::AddressBytes(Kind kind, uint8_t command)
{
    return kind == kWide && command == kRead2 ? 4 : (uint32_t)kind + 1;   // ("fast read" has an empty byte behind the address)
}

uint32_t NdsSaveChip::Address(Kind kind, uint8_t command, const std::vector<uint8_t>& sent)
{
    uint32_t a = 0;
    for (uint32_t i = 0; i <= (uint32_t)kind; i++) a = a << 8 | (i < sent.size() ? sent[i] : 0);
    if (kind == kTiny && (command == kWrite2 || command == kRead2)) a += 0x100;
    return a;
}

uint8_t& NdsSaveChip::At(Kind kind, uint32_t address)
{
    std::vector<uint8_t>& m = m_memory[kind];
    // (a chip of known size wraps behind its end, as melonDS 068ef39 does: src/NDSCart/CartRetail.cpp, SRAMAddr & (SRAMLength-1).
    // Like melonDS, a write across a page isn't wrapped inside the page: no game does that, and no byte is lost either way)
    address &= (m_wrap && KindOf(m_wrap) == kind ? m_wrap : kLargest) - 1;
    if (kind == kWide && address >= m.size()) m.resize(std::bit_ceil(address + 1), 0xFF);   // (as large as it is used)
    return m[address & (m.size() - 1)];
}

void NdsSaveChip::Rebuild()
{
    for (int k = 0; k < kKinds; k++)
    {
        m_memory[k].clear();
        m_covered[k].clear();
        m_blocks[k].clear();
        m_torn[k] = 0, m_third[k] = false, m_used[k] = 0;
        if (!Lives(k)) continue;
        const size_t size = k == kTiny ? kTinySize : k == kSmall ? kSmallSize : std::max<size_t>(kSmallSize, m_file.size());
        m_memory[k].assign(size, 0xFF);
        std::copy_n(m_file.begin(), std::min(size, m_file.size()), m_memory[k].begin());
    }
    for (const auto& [place, w] : m_writes) Apply(w);
}

bool NdsSaveChip::Covered(Kind kind, uint32_t address) const
{
    address &= kMost[kind] - 1;
    return address < m_covered[kind].size() && m_covered[kind][address];
}

// A new game has written [address, end) there
void NdsSaveChip::Cover(Kind kind, uint32_t address, uint32_t end)
{
    std::vector<bool>& c = m_covered[kind];
    end = std::min(end, kMost[kind]);
    if (address >= end) return;
    if (c.size() < end) c.resize(end);
    std::fill(c.begin() + address, c.begin() + end, true);
    // Does it take a part of another block, and only a part? (One inside another is a field of a record)
    auto& blocks = m_blocks[kind];
    const auto next = blocks.upper_bound(address);
    // Two such cases count, or one of two blocks that begin nearly at the same place, which no game would do
    if (next != blocks.end() && next->first < end && next->second > end) m_torn[kind] += next->first - address <= 8 ? 2 : 1;
    if (const auto before = blocks.lower_bound(address); before != blocks.begin())
        if (const auto& [from, to] = *std::prev(before); to > address && to < end) m_torn[kind] += address - from <= 8 ? 2 : 1;
    blocks[address] = end;
}

// The kind is beyond doubt: from here on a write goes into the memory and needn't be remembered
void NdsSaveChip::Settle()
{
    m_settled = true;
    m_file = File();
    m_new = false;
    m_writes.clear();
    m_places.clear();
    m_writeBytes = 0;
    m_seen.clear();
    m_begun.clear();
    for (int k = 0; k < kKinds; k++)
        if (k != m_kind) m_memory[k] = {};
        else m_covered[k] = {}, m_blocks[k].clear();
    std::fill(std::begin(m_couldBe), std::end(m_couldBe), false);
}

void NdsSaveChip::Apply(const Write& w)
{
    for (int k = 0; k < kKinds; k++)
        if (Lives(k)) ApplyTo((Kind)k, w);
}

void NdsSaveChip::ApplyTo(Kind kind, const Write& w)
{
    const uint32_t address = Address(kind, w.command, w.sent), first = AddressBytes(kind, w.command);
    if (Erases(w.command))
    {
        if (kind != kWide) return;
        const uint32_t size = w.command == kErasePage ? 0x100 : 0x10000;
        for (uint32_t i = 0; i < size; i++) At(kind, (address & ~(size - 1)) + i) = 0xFF;
        return;
    }
    if (kind == kSmall && w.command == kWrite2) return;   // (this kind has no such command)
    // Flash can only clear bits, unless the command erases first. A save of 256 KB or more is flash's, or one of 128 KB
    // that somebody filled up: until an erase shows it, a write that does no more than clear bits (FF: leave the byte
    // alone) is taken as flash takes it, and any other one as the 128 KB chip does, as flash couldn't do what is asked
    bool clears = kind == kWide && w.command == kWrite && m_flash;
    if (!clears && kind == kWide && w.command == kWrite && m_settled && m_file.size() >= 256 << 10)
    {
        bool data = false;
        clears = true;
        for (uint32_t i = first; i < w.sent.size() && clears; i++)
            if (const uint8_t b = w.sent[i]; b != 0xFF) data = true, clears = (At(kind, address + i - first) & b) == b;
        clears &= data;
    }
    for (uint32_t i = first; i < w.sent.size(); i++)
    {
        uint8_t& to = At(kind, address + i - first);
        to = clears ? to & w.sent[i] : w.sent[i];
    }
    if (w.sent.size() <= first) return;
    const uint32_t size = m_wrap && KindOf(m_wrap) == kind ? m_wrap : kLargest;
    const uint32_t at = address & (size - 1), end = at + (uint32_t)w.sent.size() - first;
    m_used[kind] = std::max(m_used[kind], std::min(end, size));
    if (!m_new) return;
    m_third[kind] |= w.sent[first] != 0;
    Cover(kind, at, end);
}

void NdsSaveChip::Remember(Write w)
{
    // The same place written again at the same length: whatever the kind, only the last one counts. (Not
    // for flash's plain write, which depends on what was there)
    if (!Erases(w.command) && !(m_flash && w.command == kWrite))
    {
        uint64_t key = (uint64_t)w.command << 56 | (uint64_t)(w.sent.size() & 0xFFFFFFFF) << 24;
        for (size_t i = 0; i < 3 && i < w.sent.size(); i++) key ^= (uint64_t)w.sent[i] << (8 * i);
        const auto [it, fresh] = m_places.try_emplace(key, m_next);
        if (!fresh)
        {
            if (const auto old = m_writes.find(it->second); old != m_writes.end())
            {
                m_writeBytes -= old->second.sent.size() + kPerWrite;
                m_writes.erase(old);
            }
            it->second = m_next;
        }
    }
    m_writeBytes += w.sent.size() + kPerWrite;
    m_writes.emplace(m_next++, std::move(w));
}

void NdsSaveChip::Select()
{
    m_count = 0;
    m_command = 0;
    m_sent.clear();
}

uint8_t NdsSaveChip::Transfer(uint8_t value)
{
    if (m_count++ == 0)
    {
        m_command = value;
        if (value == kWriteOn || value == kWriteOff) return m_writeEnabled = value == kWriteOn, 0;
        return 0xFF;
    }
    if (m_sent.size() < (Reads(m_command) ? 4 : kMostRemembered)) m_sent.push_back(value);
    if (m_command == kStatus) return (uint8_t)((m_writeEnabled ? 2 : 0) | m_protect | (m_kind == kTiny ? 0xF0 : 0));
    if (Reads(m_command))
    {
        const uint32_t n = m_count - 1, first = AddressBytes(m_kind, m_command);
        if (Open()) return Answer(n);
        return n <= first ? 0 : At(m_kind, Address(m_kind, m_command, m_sent) + n - first - 1);
    }
    return Writes(m_command) || Erases(m_command) || m_command == kSetStatus ? 0 : 0xFF;
}

// While the kind is looked for. A game takes no notice of what comes back while it still sends the address,
// so each byte can be the answer of a kind that has got its address already
uint8_t NdsSaveChip::Answer(uint32_t n)
{
    if (n == 4)
    {
        // Zeros are sent behind the address: something else there is a part of it. (Both looked at together: a
        // game that sends something else everywhere says nothing by it)
        bool news = false;
        for (int k = 0; k < kKinds; k++)
            for (uint32_t i = AddressBytes((Kind)k, m_command); i < 4; i++) news |= m_sent[i] && !m_behind[k], m_behind[k] |= m_sent[i] != 0;
        if (news) Decide();
        if (m_restart) return 0;
        if (!Open()) return At(m_kind, Address(m_kind, m_command, m_sent) + n - AddressBytes(m_kind, m_command) - 1);   // (beyond doubt now)
    }
    const auto has = [&](int k) { return n > AddressBytes((Kind)k, m_command) && !(k == kSmall && m_command == kRead2); };
    if (n <= 4)
    {
        // The kind that is taken for right answers, unless the game has never written there and has under another one
        bool out[kKinds];
        Out(out);
        int best = -1;
        for (int k = 0; k < kKinds; k++)
        {
            if (!has(k)) continue;
            const int worth = (out[k] ? 0 : 4) + (Covered((Kind)k, Address((Kind)k, m_command, m_sent)) ? 2 : 0) + (k == m_kind);
            if (worth >= best) best = worth, m_pick = (Kind)k;
        }
        if (best < 0) return 0;
    }
    const auto byte = [&](Kind k) { return At(k, Address(k, m_command, m_sent) + n - AddressBytes(k, m_command) - 1); };
    const uint8_t given = byte(m_pick);
    for (int k = 0; k < kKinds; k++)
        if (k != m_pick && has(k) && byte((Kind)k) != given)
        {
            m_differed[k] = true;
            m_hidden[k] = m_hidden[k] || Covered((Kind)k, Address((Kind)k, m_command, m_sent) + n - AddressBytes((Kind)k, m_command) - 1);
        }
    return given;
}

void NdsSaveChip::Restarted()
{
    m_restart = false;
    std::fill(std::begin(m_differed), std::end(m_differed), false);
    std::fill(std::begin(m_hidden), std::end(m_hidden), false);
}

bool NdsSaveChip::Release()
{
    const uint32_t n = m_count ? m_count - 1 : 0;
    m_count = 0;
    if (!n) return false;
    if (m_command == kSetStatus) m_protect = m_sent[0] & 0x0C, m_writeEnabled = false;
    // (without "write on" before it the chip takes no notice of a write)
    const bool changes = m_writeEnabled && ((Writes(m_command) && n > 1) || (Erases(m_command) && n >= 3));
    if (!Reads(m_command) && !changes) return false;
    if (!m_flash && changes && (Erases(m_command) || (m_command == kWrite2 && n > 17)))   // (17: the smallest chip's page)
    {
        // (known by its commands only: a large file can also be a small save that somebody filled up)
        m_flash = true;
        if (!m_settled) Rebuild();
    }
    if (!m_chosen && !m_full && !m_restart)
    {
        Judge(n);
        Decide();
    }
    if (Reads(m_command))
    {
        if (n > AddressBytes(m_kind, m_command) && m_new)
            m_used[m_kind] = std::max(m_used[m_kind], std::min(kLargest, Address(m_kind, m_command, m_sent) + n - AddressBytes(m_kind, m_command)));
        return false;
    }
    m_writeEnabled = false;
    if (m_restart) return true;
    Write w{ m_command, m_sent };
    Apply(w);
    m_written = m_wroteNow = true;
    if (!m_settled && !m_full) Remember(std::move(w));
    if (m_writeBytes > kMostRemembered && !m_settled)
    {
        if (m_new && m_sure) Settle();
        else m_full = true;
    }
    return true;
}

// Does the command make no sense for a chip of this kind? Only what a game never sends to its own chip:
// everything else about a save that is there rests on this
bool NdsSaveChip::Impossible(Kind kind, uint8_t c, uint32_t n) const
{
    if (Erases(c)) return kind != kWide;
    if (kind == kSmall && c == kWrite2) return true;
    const uint32_t first = AddressBytes(kind, c);
    if (n < first) return true;                              // not even an address
    if (n == first) return false;                            // (no data: a read of nothing)
    const uint32_t length = n - first, address = Address(kind, c, m_sent), page = kind == kTiny ? 16 : 256;
    if (Writes(c) && kind != kSmall && address % page + length > page) return true;   // EEPROM and flash write inside one page (FRAM has none)
    if (length > kMost[kind]) return true;
    // Behind the end of the chip. A save that may have been filled up is at least that large, or it isn't that kind
    return kind == kWide && address >= (!m_new && (m_couldBe[kTiny] || m_couldBe[kSmall]) ? m_file.size() : kLargest);
}

void NdsSaveChip::Judge(uint32_t n)
{
    const uint8_t sort = Reads(m_command) ? kSortRead : Erases(m_command) ? kSortErase : kSortWrite;
    for (int k = 0; k < kKinds; k++)
        if (Impossible((Kind)k, m_command, n)) m_against[k] |= sort;
    if (m_new) Weigh(n);
}

void NdsSaveChip::Weigh(uint32_t n)
{
    const uint8_t c = m_command;
    if (Erases(c) || (c == kWrite2 && n > 17))
    {
        m_points[kWide] += 8, m_points[kSmall] -= 8, m_points[kTiny] -= 8;
        return;
    }
    uint64_t key = (uint64_t)c << 56 | (uint64_t)(n & 0xFFFFFF) << 32;
    for (size_t i = 0; i < 4 && i < m_sent.size(); i++) key |= (uint64_t)m_sent[i] << (8 * i);
    // What a game reads is what it wrote: is every byte of it written, under one kind and not under another?
    if (Reads(c) && !m_writes.empty() && n > 4 && m_seen.size() < kMostSeen && m_seen.insert(~key).second)   // (each place once)
    {
        bool out[kKinds], full[kKinds] = {}, begins[kKinds] = {}, any = false;
        Out(out);
        for (int k = 0; k < kKinds; k++)
        {
            const uint32_t from = Address((Kind)k, c, m_sent), length = n - AddressBytes((Kind)k, c);
            if (out[k]) continue;
            begins[k] = full[k] = Covered((Kind)k, from);
            for (uint32_t i = 1; i < length && full[k]; i++) full[k] = Covered((Kind)k, from + i);
            any |= full[k];
        }
        for (int k = 0; k < kKinds && any; k++)
            if (!out[k]) m_points[k] += full[k] ? 6 : begins[k] ? 0 : -6;
    }
    if (m_seen.size() >= kMostSeen || !m_seen.insert(key).second) return;
    m_judged++;
    // And it writes where it has looked before: a read of the same length began at this address, if the byte
    // behind it is the first one of the data and not a part of the address
    for (int k = kTiny; Writes(c) && k <= kSmall; k++)
    {
        const uint32_t first = AddressBytes((Kind)k, c);
        if (n <= first || !m_sent[first]) continue;
        const uint64_t read = (uint64_t)(c == kWrite ? kRead : kRead2) << 56 | (uint64_t)(n & 0xFFFFFF) << 32 | (key & ((1u << 8 * first) - 1));
        if (!m_seen.contains(read) || !m_seen.insert(~read ^ 1ull << 63).second) continue;   // (each place once)
        for (int j = 0; j < kKinds; j++) m_points[j] += j == k ? 6 : -6;
    }
    if (c == kWrite2 || c == kRead2) m_points[kSmall] -= 8;      // (it has neither)
    for (int k = 0; k < kKinds; k++)
    {
        const Kind kind = (Kind)k;
        const uint32_t first = AddressBytes(kind, c), address = Address(kind, c, m_sent), length = n - first;
        if (n <= first || Impossible(kind, c, n)) { m_points[k] -= 4; continue; }
        if (length % 4 == 0) m_points[k] += 1;
        if (length >= 16 && length % 16 == 0) m_points[k] += 2;
        if (address && m_lastCommand[k] == c && m_lastEnd[k] == address && length > 1) m_points[k] += 4;
        m_lastCommand[k] = c;
        m_lastEnd[k] = address + length;
    }
}

void NdsSaveChip::Decide()
{
    if (!m_new)
    {
        if (m_against[m_kind] && m_settled)
        {
            // From here on nothing goes into the save, but the game's writes are kept beside it
            m_file = File();
            m_settled = false;
        }
        if (m_settled) return;
        int others = 0;
        Kind other = m_kind;
        for (const Kind k : { kTiny, kSmall })
            if (m_couldBe[k] && k != m_kind && !m_against[k]) others++, other = k;
        if (!m_against[m_kind]) { if (!others) Settle(); return; }
        if (!Several(m_against[m_kind]) || others != 1) return;
        // The game has read the save in the wrong way: it starts over, and what it wrote since is built on nonsense
        m_kind = other;
        m_writes.clear();
        m_places.clear();
        m_writeBytes = 0;
        m_written = m_wroteNow = false;
        m_changes++;
        m_restart = true;
        Rebuild();
        Settle();
        return;
    }
    bool out[kKinds];
    Out(out);
    int left = 0, best = m_kind, second = 0;
    for (int k = 0; k < kKinds; k++) left += !out[k];
    // (none is left: the game does something this doesn't know. Not sure, then)
    if (!left) { m_sure = false; return; }
    for (int k = 0; k < kKinds; k++)
        if (!out[k] && (out[best] || m_points[k] > m_points[best])) best = k;
    for (int k = 0; k < kKinds; k++)
        if (!out[k] && k != best) second = std::max(second, m_points[k]);
    const bool clear = left == 1 || (m_points[best] >= std::max(kEnough, m_judged / 2) && m_points[best] >= 3 * second);
    if (best == m_kind)
    {
        m_sure = m_sure || clear;
        if (m_sure && m_against[(m_kind + 1) % kKinds] && m_against[(m_kind + 2) % kKinds]) Settle();
        return;
    }
    // Another kind. If an earlier start has saved something and the game has been given something else, it
    // starts over with that; what it has written since is built on nonsense and is put aside, not lost
    const bool nonsense = m_continued && m_differed[best];
    if (nonsense && m_wroteNow && (!clear || m_rollbacks)) { m_sure = false; return; }   // (only for a good reason, and once)
    if (nonsense && m_wroteNow)
    {
        m_rollbacks++;
        m_dropped = Notes({});
        m_writes = m_begun, m_places.clear(), m_writeBytes = 0;
        for (const auto& [place, w] : m_writes) m_writeBytes += w.sent.size() + kPerWrite;
        m_wroteNow = false;
        Rebuild();
    }
    m_kind = (Kind)best;
    m_changes++;
    m_sure = clear;
    m_restart = nonsense;
    if (!m_restart && m_sure && m_against[(m_kind + 1) % kKinds] && m_against[(m_kind + 2) % kKinds]) Settle();
}

// Which kinds the game's commands rule out
void NdsSaveChip::Out(bool (&out)[3]) const
{
    for (int k = 0; k < kKinds; k++)
        out[k] = m_against[k] || (m_behind[k] && !m_behind[kWide]) || (m_torn[k] >= 2 && !m_third[k]);
}

bool NdsSaveChip::Certain() const
{
    bool out[kKinds];
    Out(out);
    return Sure() && (!m_new || m_chosen || out[kTiny] + out[kSmall] + out[kWide] == 2);
}

bool NdsSaveChip::Doubtful() const
{
    if (!m_new || m_chosen || !m_continued || !m_wroteNow) return false;
    bool out[kKinds];
    Out(out);
    for (int k = 0; k < kKinds; k++)
        if (k != m_kind && !out[k] && m_hidden[k]) return true;
    return false;
}

std::vector<uint8_t> NdsSaveChip::File() const
{
    if (!m_written || (!m_new && !m_settled)) return m_file;
    const size_t least = m_chosen ? m_chosen : m_kind == kTiny ? kTinySize : m_kind == kSmall ? 8 << 10 : m_flash ? 256 << 10 : 128 << 10;
    size_t size = std::max(least, m_file.size());
    for (const size_t s : kSizes)
        if (s >= size) { size = s; if (s >= m_used[m_kind]) break; }
    std::vector<uint8_t> out = m_file;
    out.resize(size, 0xFF);
    std::copy_n(m_memory[m_kind].begin(), std::min(size, m_memory[m_kind].size()), out.begin());
    return out;
}
