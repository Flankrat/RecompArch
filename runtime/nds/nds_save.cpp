// SPDX-License-Identifier: GPL-3.0-or-later
// nds_save.cpp: see nds_save.h
#include "nds_save.h"

#include <algorithm>
#include <iterator>

namespace
{
// Commands. 0A and 0B mean one thing on the smallest chip and another on flash
constexpr uint8_t kSetStatus = 0x01, kWrite = 0x02, kRead = 0x03, kWriteOff = 0x04, kStatus = 0x05, kWriteOn = 0x06,
                  kWrite2 = 0x0A, kRead2 = 0x0B, kWake = 0xAB, kSleep = 0xB9, kEraseSector = 0xD8, kErasePage = 0xDB;
constexpr size_t kSizes[] = { 512, 8 << 10, 32 << 10, 64 << 10, 128 << 10, 256 << 10, 512 << 10, 1 << 20, 8 << 20 };
constexpr uint32_t kTinySize = 512, kSmallSize = 64 << 10, kWideSize = 1 << 20, kLargest = 8 << 20;
constexpr int kEnough = 2, kSettled = 48;           // points: to be sure, to stop asking
constexpr size_t kMostRemembered = 8 << 20;

bool Reads(uint8_t c) { return c == kRead || c == kRead2; }
bool Writes(uint8_t c) { return c == kWrite || c == kWrite2; }
bool Erases(uint8_t c) { return c == kEraseSector || c == kErasePage; }
bool OnlyFlash(uint8_t c, uint32_t n) { return Erases(c) || c == kSleep || c == kWake || (c == kWrite2 && n > 17); }   // (17: the smallest chip's page)
}   // namespace

bool NdsSaveChip::KnownSize(size_t bytes) { return std::find(std::begin(kSizes), std::end(kSizes), bytes) != std::end(kSizes); }

NdsSaveChip::NdsSaveChip(std::vector<uint8_t> file) : m_file(std::move(file))
{
    if (!m_file.empty())
    {
        m_kind = m_file.size() <= kTinySize ? kTiny : m_file.size() <= kSmallSize ? kSmall : kWide;
        m_points[m_kind] = 1;
    }
    Rebuild();
}

uint32_t NdsSaveChip::AddressBytes(Kind kind, uint8_t command)
{
    return kind == kWide && command == kRead2 ? 4 : (uint32_t)kind + 1;   // ("fast read" has an empty byte behind the address)
}

uint32_t NdsSaveChip::Address(Kind kind, uint8_t command, const std::vector<uint8_t>& sent) const
{
    uint32_t a = 0;
    for (uint32_t i = 0; i <= (uint32_t)kind; i++) a = a << 8 | (i < sent.size() ? sent[i] : 0);
    if (kind == kTiny && (command == kWrite2 || command == kRead2)) a += 0x100;
    return a;
}

uint8_t& NdsSaveChip::At(uint32_t address)
{
    address &= kLargest - 1;
    if (m_kind == kWide && address >= m_memory.size()) m_memory.resize(kLargest, 0xFF);
    return m_memory[address & (m_memory.size() - 1)];
}

void NdsSaveChip::Rebuild()
{
    const size_t size = m_kind == kTiny ? kTinySize : m_kind == kSmall ? kSmallSize : std::max<size_t>(kWideSize, m_file.size() > kWideSize ? kLargest : 0);
    m_memory.assign(size, 0xFF);
    std::copy_n(m_file.begin(), std::min(size, m_file.size()), m_memory.begin());
    m_used = 0;
    for (const Write& w : m_writes) Apply(w);
}

void NdsSaveChip::Apply(const Write& w)
{
    const uint32_t address = Address(m_kind, w.command, w.sent), first = AddressBytes(m_kind, w.command);
    if (Erases(w.command))
    {
        if (m_kind != kWide) return;
        const uint32_t size = w.command == kErasePage ? 0x100 : 0x10000;
        for (uint32_t i = 0; i < size; i++) At((address & ~(size - 1)) + i) = 0xFF;
        return;
    }
    for (uint32_t i = first; i < w.sent.size(); i++)
    {
        uint8_t& to = At(address + i - first);
        // (flash can only clear bits, unless the command erases first)
        to = m_kind == kWide && m_flash && w.command == kWrite ? to & w.sent[i] : w.sent[i];
    }
    if (w.sent.size() > first) m_used = std::max(m_used, (address & (kLargest - 1)) + (uint32_t)w.sent.size() - first);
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
        return n <= first ? 0 : At(Address(m_kind, m_command, m_sent) + n - first - 1);
    }
    return Writes(m_command) || Erases(m_command) || m_command == kSetStatus ? 0 : 0xFF;
}

bool NdsSaveChip::Release()
{
    const uint32_t n = m_count ? m_count - 1 : 0;
    m_count = 0;
    if (!n && m_command != kSleep && m_command != kWake) return false;
    if (!m_flash && OnlyFlash(m_command, n))
    {
        // (known by its commands only: a large file can also be a small save that somebody filled up)
        m_flash = true;
        if (!m_settled) Rebuild();
    }
    if (!m_settled) Judge(n);
    if (m_command == kSetStatus && n) m_protect = m_sent[0] & 0x0C;
    const bool changes = m_writeEnabled && ((Writes(m_command) && n > 1) || (Erases(m_command) && n >= 3));
    if (changes || m_command == kSetStatus) m_writeEnabled = false;
    if (Reads(m_command) && n > AddressBytes(m_kind, m_command))
        m_used = std::max(m_used, std::min(kLargest, Address(m_kind, m_command, m_sent) + n - AddressBytes(m_kind, m_command)));
    if (changes && !m_restart)
    {
        const Write w{ m_command, m_sent };
        if (m_settled) Apply(w);
        else if ((m_writeBytes += n) > kMostRemembered) m_overflow = true;
        else m_writes.push_back(w), Apply(w);
        m_written = true;
    }
    if (!m_settled) Decide();
    return changes;
}

// What the transfer says about each reading of it
void NdsSaveChip::Judge(uint32_t n)
{
    const uint8_t c = m_command;
    if (OnlyFlash(c, n))
    {
        m_points[kWide] += 8, m_points[kSmall] -= 8, m_points[kTiny] -= 8;
        return;
    }
    if (!Reads(c) && !Writes(c)) return;
    uint64_t key = (uint64_t)c << 56 | (uint64_t)(n & 0xFFFFFF) << 32;
    for (size_t i = 0; i < 4 && i < m_sent.size(); i++) key |= (uint64_t)m_sent[i] << (8 * i);
    if (!m_seen.insert(key).second) return;
    m_judged++;
    if (c == kWrite2 || c == kRead2) m_points[kSmall] -= 8;      // (it has neither)
    for (int k = 0; k < kKinds; k++)
    {
        const Kind kind = (Kind)k;
        const uint32_t first = AddressBytes(kind, c), address = Address(kind, c, m_sent), page = kind == kTiny ? 16 : 256;
        if (n <= first) { m_points[k] -= 4; continue; }          // an address and no data
        const uint32_t length = n - first;
        // EEPROM and flash write inside one page (the 8 to 64 KB kind can be FRAM, which has none)
        if (Writes(c) && kind != kSmall && address % page + length > page) { m_points[k] -= 4; continue; }
        if (kind == kTiny && length > kTinySize) { m_points[k] -= 4; continue; }
        if (address >= kLargest) { m_points[k] -= 4; continue; } // no chip is that large
        if (length % 4 == 0) m_points[k] += 1;
        if (length >= 16 && length % 16 == 0) m_points[k] += 2;
        if (address && m_lastCommand[k] == c && m_lastEnd[k] == address && length > 1) m_points[k] += 4;
        m_lastCommand[k] = c;
        m_lastEnd[k] = address + length;
    }
}

void NdsSaveChip::Decide()
{
    int best = 0;
    for (int k = 1; k < kKinds; k++) if (m_points[k] > m_points[best]) best = k;
    int second = 0;
    for (int k = 0; k < kKinds; k++) if (k != best) second = std::max(second, m_points[k]);
    m_sure = !m_overflow && m_points[best] >= std::max(kEnough, m_judged / 2) && m_points[best] >= 3 * second;
    const Kind now = m_points[best] > second ? (Kind)best : m_kind;
    if (now != m_kind && (m_file.empty() || m_sure))
    {
        // With a save there, the game has read it in the wrong way: it has to start over, and what it wrote
        // since is built on nonsense
        if (!m_file.empty()) m_restart = true, m_writes.clear(), m_writeBytes = 0, m_written = false;
        m_kind = now;
        Rebuild();
    }
    if (m_sure && m_points[best] >= kSettled && m_kind == best)
    {
        m_settled = true;
        m_writes.clear();
        m_seen.clear();
    }
}

std::vector<uint8_t> NdsSaveChip::File() const
{
    if (!m_written) return m_file;
    const size_t least = m_kind == kTiny ? kTinySize : m_kind == kSmall ? 8 << 10 : m_flash ? 256 << 10 : 128 << 10;
    size_t size = std::max(least, m_file.size());
    for (const size_t s : kSizes)
        if (s >= size) { size = s; if (s >= m_used) break; }
    std::vector<uint8_t> out = m_file;
    out.resize(size, 0xFF);
    std::copy_n(m_memory.begin(), std::min(size, m_memory.size()), out.begin());
    return out;
}
