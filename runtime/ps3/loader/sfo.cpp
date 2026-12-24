// SPDX-License-Identifier: GPL-3.0-or-later
// PARAM.SFO (sfo.h). Layout: a 20-byte header ("\0PSF", version, where the keys and the values begin, how
// many entries), then 16 bytes per entry (where its key is in the key table, its format, its length, its
// room, where its value is in the value table). All numbers little-endian.
#include "sfo.h"

#include <algorithm>
#include <cstring>

namespace ps3
{
namespace
{
constexpr size_t kHeader = 20, kEntry = 16;
constexpr uint32_t kVersion = 0x00000101;

uint32_t Le(const uint8_t* p, int bytes)
{
    uint32_t v = 0;
    for (int k = bytes - 1; k >= 0; k--) v = v << 8 | p[k];
    return v;
}
void PutLe(std::vector<uint8_t>& f, size_t at, uint32_t v, int bytes)
{
    for (int k = 0; k < bytes; k++) f[at + size_t(k)] = uint8_t(v >> (8 * k));
}
bool Fail(std::string* why, const char* text)
{
    if (why) *why = text;
    return false;
}
uint32_t Room4(size_t bytes) { return uint32_t((bytes + 3) & ~size_t(3)); }
} // namespace

const Sfo::Entry* Sfo::Find(const std::string& key) const
{
    for (const Entry& e : entries)
        if (e.key == key) return &e;
    return nullptr;
}
std::string Sfo::Text(const std::string& key) const
{
    const Entry* e = Find(key);
    return e && e->format != kNumber ? e->text : std::string();
}
bool Sfo::Number(const std::string& key, uint32_t& value) const
{
    const Entry* e = Find(key);
    if (!e || e->format != kNumber) return false;
    value = e->number;
    return true;
}
void Sfo::SetText(const std::string& key, const std::string& value, uint32_t room)
{
    auto at = std::lower_bound(entries.begin(), entries.end(), key, [](const Entry& e, const std::string& k) { return e.key < k; });
    if (at == entries.end() || at->key != key) at = entries.insert(at, Entry{ key, kText, {}, 0, 0 });
    if (at->format == kNumber) at->format = kText, at->room = 0;
    if (room) at->room = room;
    if (at->room < value.size() + (at->format == kText ? 1 : 0)) at->room = Room4(value.size() + 1);
    at->text = value;
}
void Sfo::SetNumber(const std::string& key, uint32_t value)
{
    auto at = std::lower_bound(entries.begin(), entries.end(), key, [](const Entry& e, const std::string& k) { return e.key < k; });
    if (at == entries.end() || at->key != key) at = entries.insert(at, Entry{ key, kNumber, {}, 0, 4 });
    at->format = kNumber, at->room = 4, at->text.clear(), at->number = value;
}

namespace
{
bool ReadInto(const uint8_t* data, size_t size, Sfo& out, std::string* why)
{
    if (size < kHeader || std::memcmp(data, "\0PSF", 4) != 0) return Fail(why, "not a PARAM.SFO");
    if (size > kSfoMostBytes) return Fail(why, "too big for a PARAM.SFO");
    if (Le(data + 4, 4) != kVersion) return Fail(why, "a PARAM.SFO of an unknown version");
    const size_t keys = Le(data + 8, 4), values = Le(data + 12, 4), count = Le(data + 16, 4);
    if (count > kSfoMostEntries) return Fail(why, "too many entries");
    if (kHeader + count * kEntry > size || keys < kHeader + count * kEntry || keys > size || values > size || values < keys)
        return Fail(why, "its tables lie outside the file");
    for (size_t n = 0; n < count; n++)
    {
        const uint8_t* const e = data + kHeader + n * kEntry;
        Sfo::Entry entry;
        const size_t key_at = keys + Le(e, 2);
        entry.format = uint16_t(Le(e + 2, 2));
        const uint32_t length = Le(e + 4, 4);
        entry.room = Le(e + 8, 4);
        const size_t value_at = values + size_t(Le(e + 12, 4));
        if (key_at >= values) return Fail(why, "a key lies outside its table");
        const void* const end = std::memchr(data + key_at, 0, values - key_at);
        if (!end || end == data + key_at) return Fail(why, "a key without an end");
        entry.key.assign(reinterpret_cast<const char*>(data + key_at), static_cast<const uint8_t*>(end) - (data + key_at));
        if (length > entry.room || value_at > size || entry.room > size - value_at) return Fail(why, "a value lies outside the file");
        switch (entry.format)
        {
        case Sfo::kNumber:
            if (length != 4 || entry.room != 4) return Fail(why, "a number that isn't 4 bytes");
            entry.number = Le(data + value_at, 4);
            break;
        case Sfo::kText: {
            // The length counts the 0; a text may end earlier, never later. Length 0 marks an entry that isn't
            // used: an empty text that keeps its room.
            if (length == 0) break;
            const void* const z = std::memchr(data + value_at, 0, length);
            if (!z) return Fail(why, "a text without its 0");
            entry.text.assign(reinterpret_cast<const char*>(data + value_at), static_cast<const uint8_t*>(z) - (data + value_at));
            break;
        }
        case Sfo::kTextUnended:
            entry.text.assign(reinterpret_cast<const char*>(data + value_at), length);
            break;
        default:
            return Fail(why, "a value of an unknown format");
        }
        if (!out.entries.empty() && out.entries.back().key >= entry.key) return Fail(why, "keys out of order or twice");
        out.entries.push_back(std::move(entry));
    }
    return true;
}
} // namespace

bool Sfo_Read(const uint8_t* data, size_t size, Sfo& out, std::string* why)
{
    out = {};
    if (ReadInto(data, size, out, why)) return true;
    out = {}; // nothing of a damaged one
    return false;
}

std::vector<uint8_t> Sfo_Write(const Sfo& sfo)
{
    std::vector<Sfo::Entry> entries = sfo.entries;
    std::sort(entries.begin(), entries.end(), [](const Sfo::Entry& a, const Sfo::Entry& b) { return a.key < b.key; });
    size_t key_bytes = 0, value_bytes = 0;
    for (Sfo::Entry& e : entries)
    {
        const size_t need = e.format == Sfo::kNumber ? 4 : e.text.size() + (e.format == Sfo::kText ? 1 : 0);
        if (e.format == Sfo::kNumber) e.room = 4;
        else if (e.room < need) e.room = Room4(need);
        key_bytes += e.key.size() + 1;
        value_bytes += e.room;
    }
    const size_t keys = kHeader + entries.size() * kEntry, values = Room4(keys + key_bytes);
    std::vector<uint8_t> f(values + value_bytes, 0);
    std::memcpy(f.data(), "\0PSF", 4);
    PutLe(f, 4, kVersion, 4);
    PutLe(f, 8, uint32_t(keys), 4);
    PutLe(f, 12, uint32_t(values), 4);
    PutLe(f, 16, uint32_t(entries.size()), 4);
    size_t key_at = 0, value_at = 0;
    for (size_t n = 0; n < entries.size(); n++)
    {
        const Sfo::Entry& e = entries[n];
        const size_t at = kHeader + n * kEntry;
        const uint32_t length = e.format == Sfo::kNumber ? 4 : uint32_t(e.text.size() + (e.format == Sfo::kText ? 1 : 0));
        PutLe(f, at, uint32_t(key_at), 2);
        PutLe(f, at + 2, e.format, 2);
        PutLe(f, at + 4, length, 4);
        PutLe(f, at + 8, e.room, 4);
        PutLe(f, at + 12, uint32_t(value_at), 4);
        std::memcpy(f.data() + keys + key_at, e.key.c_str(), e.key.size() + 1);
        if (e.format == Sfo::kNumber) PutLe(f, values + value_at, e.number, 4);
        else std::memcpy(f.data() + values + value_at, e.text.data(), e.text.size());
        key_at += e.key.size() + 1;
        value_at += e.room;
    }
    return f;
}
} // namespace ps3
