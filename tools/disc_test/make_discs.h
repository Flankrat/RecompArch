// SPDX-License-Identifier: GPL-3.0-or-later
// Small made-up disc images for recomparch_disc_test and recomparch_fuzz: every sector is a pattern
// worked out from its number, no byte comes from a real disc. The packed kinds are written with blocks
// that are stored inside their packing, so no packer is needed.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace make_discs {

using Data = std::vector<uint8_t>;

inline void Add(Data& to, const Data& more) { to.insert(to.end(), more.begin(), more.end()); }
inline void Add(Data& to, const std::string& more) { to.insert(to.end(), more.begin(), more.end()); }
inline void Le(Data& to, uint64_t v, int bytes) { for (int i = 0; i < bytes; i++) to.push_back((uint8_t)(v >> 8 * i)); }
inline void Be(Data& to, uint64_t v, int bytes) { for (int i = bytes; i--;) to.push_back((uint8_t)(v >> 8 * i)); }

// The 2048 bytes of sector n, and one of music
inline Data User(uint64_t n)
{
    Data d(2048);
    for (size_t i = 0; i < d.size(); i++) d[i] = (uint8_t)(n * 31 + i * 7 + (i >> 8) * n);
    return d;
}
inline Data Music(uint64_t n)
{
    Data d(2352);
    for (size_t i = 0; i < d.size(); i++) d[i] = (uint8_t)(n * 13 + i * 5 + (i >> 7) + 1);
    return d;
}
// A whole data sector: sync, header, (Mode 2: subheader,) data; its checksums are left at zero
inline Data Raw(uint64_t n, int mode)
{
    const uint64_t t = n + 150;
    auto bcd = [](uint64_t v) { return (uint8_t)(v / 10 % 10 << 4 | v % 10); };
    Data d = { 0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0, bcd(t / 4500), bcd(t / 75 % 60), bcd(t % 75), (uint8_t)mode };
    if (mode == 2) for (int i = 0; i < 2; i++) Add(d, Data{ 1, (uint8_t)(n & 31), 0x08, (uint8_t)(n >> 5) });
    Add(d, User(n));
    d.resize(2352);
    return d;
}
// The 12 bytes of Q for a data sector of track 1, checksum included; `wrong`: a checksum that isn't right
inline Data Q(uint64_t n, bool wrong = false)
{
    auto bcd = [](uint64_t v) { return (uint8_t)(v / 10 % 10 << 4 | v % 10); };
    const uint64_t t = n + 150;
    Data q = { 0x41, 1, 1, bcd(n / 4500), bcd(n / 75 % 60), bcd(n % 75), 0, bcd(t / 4500), bcd(t / 75 % 60), bcd(t % 75) };
    uint16_t crc = 0;
    for (const uint8_t b : q)
        for (int bit = 7; bit >= 0; bit--) crc = (uint16_t)((crc << 1) ^ ((crc >> 15 ^ (b >> bit & 1)) ? 0x1021 : 0));
    crc = (uint16_t)(~crc ^ (wrong ? 0x8001 : 0));
    Be(q, crc, 2);
    return q;
}
// 96 bytes of subchannels with that Q in them, and all of P set
inline Data Sub(const Data& q, bool separate)
{
    Data s(96);
    for (int i = 0; i < 96; i++)
    {
        const bool bit = q[(size_t)i / 8] & 0x80 >> i % 8;
        if (!separate) s[(size_t)i] = (uint8_t)(0x80 | (bit ? 0x40 : 0));
        else if (i < 12) s[(size_t)i] = 0xFF, s[(size_t)i + 12] = q[(size_t)i];
    }
    return s;
}

// ---- .cdi: tracks (with the sectors of the gap before each in front of its own), and the list behind them. `extra`: the pieces that
// only some versions of the program write
struct CdiTrack { int session, kind, code; uint32_t gap, first; Data sectors; };
inline Data Cdi(const std::vector<CdiTrack>& tracks, uint32_t version, bool extra = false)
{
    Data out, list;
    for (const CdiTrack& t : tracks) Add(out, t.sectors);
    const int sessions = tracks.empty() ? 0 : tracks.back().session;
    Le(list, (uint64_t)sessions, 2);
    for (int s = 1; s <= sessions; s++)
    {
        Le(list, (uint64_t)std::count_if(tracks.begin(), tracks.end(), [&](const CdiTrack& t) { return t.session == s; }), 2);
        for (const CdiTrack& t : tracks)
        {
            if (t.session != s) continue;
            const uint32_t all = (uint32_t)(t.sectors.size() / (t.code == 0 ? 2048 : t.code == 1 ? 2336 : 2352));
            const Data mark = { 0, 0, 1, 0, 0, 0, 255, 255, 255, 255 };
            Le(list, extra, 4);
            list.resize(list.size() + (extra ? 8 : 0), 0x11);
            Add(list, mark), Add(list, mark);
            list.resize(list.size() + 4, 0x22);
            list.push_back(5), Add(list, std::string("a.cdi"));
            list.resize(list.size() + 19, 0x33);
            Le(list, extra ? 0x80000000 : 0, 4);
            list.resize(list.size() + (extra ? 8 : 0) + 2, 0x44);
            Le(list, t.gap, 4), Le(list, all - t.gap, 4);
            list.resize(list.size() + 6, 0x55);
            Le(list, (uint64_t)t.kind, 4);
            list.resize(list.size() + 12, 0x66);
            Le(list, t.first, 4), Le(list, all, 4);
            list.resize(list.size() + 16, 0x77);
            Le(list, (uint64_t)t.code, 4);
            list.resize(list.size() + 29, 0x88);
            if (version == 0x80000004) continue;
            list.resize(list.size() + 5, 0x99);
            Le(list, extra ? 0xFFFFFFFF : 0, 4);
            list.resize(list.size() + (extra ? 78 : 0), 0xAA);
        }
        list.resize(list.size() + (version == 0x80000004 ? 12 : 13), 0xBB);
    }
    const uint64_t where = version == 0x80000006 ? list.size() + 8 : out.size();
    Add(out, list), Le(out, version, 4), Le(out, where, 4);
    return out;
}

// ---- CSO, CSO 2 and ZSO
enum class Pack { Cso, Cso2, Zso };
inline Data Lz4Literals(const Data& in)
{
    Data out = { (uint8_t)(std::min<size_t>(in.size(), 15) << 4) };
    if (in.size() >= 15)
    {
        size_t left = in.size() - 15;
        for (; left >= 255; left -= 255) out.push_back(255);
        out.push_back((uint8_t)left);
    }
    Add(out, in);
    return out;
}
inline Data Stored(const Data& in)   // a deflate stream of stored blocks
{
    Data out;
    size_t at = 0;
    do
    {
        const size_t n = std::min<size_t>(in.size() - at, 65535);
        out.push_back(at + n == in.size());
        Le(out, n, 2);
        Le(out, ~n, 2);
        out.insert(out.end(), in.begin() + (ptrdiff_t)at, in.begin() + (ptrdiff_t)(at + n));
        at += n;
    } while (at < in.size());
    return out;
}
// The same, or one block with deflate's fixed codes and runs of one byte, whichever is shorter
inline Data Deflated(const Data& in)
{
    Data out;
    uint32_t hold = 0;
    int held = 0;
    auto low = [&](uint32_t v, int n) { for (hold |= v << held, held += n; held >= 8; hold >>= 8, held -= 8) out.push_back((uint8_t)hold); };
    auto code = [&](uint32_t v, int n) { while (n--) low(v >> n & 1, 1); };   // (codes go in with their highest bit first)
    auto symbol = [&](uint32_t s)
    {
        if (s < 144) code(0x30 + s, 8);
        else if (s < 256) code(0x190 + s - 144, 9);
        else if (s < 280) code(s - 256, 7);
        else code(0xC0 + s - 280, 8);
    };
    low(3, 3);   // the last block, fixed codes
    for (size_t i = 0; i < in.size();)
    {
        size_t run = 0;
        while (i && i + run < in.size() && run < 258 && in[i + run] == in[i - 1]) run++;
        if (run == 258) symbol(285), code(0, 5);          // 258 bytes from one byte back
        else if (run >= 3) symbol(257), code(0, 5), run = 3;
        else symbol(in[i]), run = 1;
        i += run;
    }
    symbol(256);
    low(0, 7);
    const Data plain = Stored(in);
    return out.size() < plain.size() ? out : plain;
}
inline Data Cso(const Data& iso, Pack kind, uint32_t block, int shift)
{
    Data out;
    Add(out, kind == Pack::Zso ? "ZISO" : "CISO");
    Le(out, 24, 4);
    Le(out, iso.size(), 8);
    Le(out, block, 4);
    out.push_back(kind == Pack::Cso2 ? 2 : 1);
    out.push_back((uint8_t)shift);
    Le(out, 0, 2);
    const size_t blocks = (iso.size() + block - 1) / block;
    std::vector<uint32_t> table;
    Data body;
    const size_t start = 24 + 4 * (blocks + 1), pad = (size_t)1 << shift;
    auto align = [&] { while ((start + body.size()) % pad) body.push_back(0xEE); };
    for (size_t k = 0; k < blocks; k++)
    {
        align();
        const Data plain(iso.begin() + (ptrdiff_t)(k * block), iso.begin() + (ptrdiff_t)std::min<size_t>(iso.size(), (k + 1) * block));
        const uint32_t at = (uint32_t)((start + body.size()) >> shift);
        const bool as_it_is = k % 3 == 0;
        if (kind == Pack::Cso2)
        {
            // (packed is what is shorter than a block: pack only blocks of one repeated byte here)
            Data packed = { 0x1F, plain[0], 1, 0 };   // LZ4: one literal, then a long match one byte back
            size_t left = plain.size() - 1 - 19;
            for (; left >= 255; left -= 255) packed.push_back(255);
            packed.push_back((uint8_t)left);
            const bool same = std::all_of(plain.begin(), plain.end(), [&](uint8_t b) { return b == plain[0]; }) && plain.size() == block;
            table.push_back(at | (same ? 0x80000000u : 0));
            Add(body, same ? packed : plain);
            if (!same) body.resize(body.size() + block - plain.size());
        }
        else
        {
            table.push_back(at | (as_it_is ? 0x80000000u : 0));
            Add(body, as_it_is ? plain : kind == Pack::Zso ? Lz4Literals(plain) : k % 3 == 1 ? Stored(plain) : Deflated(plain));
        }
    }
    align();
    table.push_back((uint32_t)((start + body.size()) >> shift));
    for (const uint32_t v : table) Le(out, v, 4);
    Add(out, body);
    return out;
}

// ---- CHD, version 5
constexpr uint32_t Tag(const char (&t)[5]) { return (uint32_t)(uint8_t)t[0] << 24 | (uint32_t)(uint8_t)t[1] << 16 | (uint32_t)(uint8_t)t[2] << 8 | (uint8_t)t[3]; }
struct ChdText { uint32_t tag; std::string text; };
inline uint16_t Crc16(const uint8_t* p, size_t n)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < n; i++)
        for (int bit = 7; bit >= 0; bit--) crc = (uint16_t)((crc << 1) ^ ((crc >> 15 ^ (p[i] >> bit & 1)) ? 0x1021 : 0));
    return crc;
}
// `data` in units; packed: with the CD codec cdzl (then unit is 2448 and a hunk has eight)
inline Data Chd(Data data, uint32_t unit, uint32_t hunk, const std::vector<ChdText>& texts, bool packed, bool parent = false)
{
    const uint64_t logical = data.size();
    data.resize((data.size() + hunk - 1) / hunk * hunk);
    const size_t hunks = data.size() / hunk;
    Data body, map;
    const size_t head = 124;
    if (!packed)
    {
        const size_t first = (head + 4 * hunks + hunk - 1) / hunk;
        for (size_t k = 0; k < hunks; k++) Be(map, first + k, 4);
        map.resize(first * hunk - head);
        body = data;
    }
    else
    {
        Data plain_map;
        std::vector<bool> bits;
        auto put = [&](uint64_t v, int n) { while (n--) bits.push_back(v >> n & 1); };
        for (int i = 0; i < 16; i++) put(4, 4);       // sixteen codes of four bits each, so code = value
        std::vector<Data> ones;
        for (size_t k = 0; k < hunks; k++)
        {
            const uint8_t* p = data.data() + k * hunk;
            Data sectors, subs;
            for (uint32_t f = 0; f < hunk / 2448; f++)
            {
                sectors.insert(sectors.end(), p + f * 2448, p + f * 2448 + 2352);
                subs.insert(subs.end(), p + f * 2448 + 2352, p + (f + 1) * 2448);
            }
            const Data a = Deflated(sectors), b = Deflated(subs);
            Data one((hunk / 2448 + 7) / 8);
            Be(one, a.size(), hunk < 65536 ? 2 : 3);
            Add(one, a);
            Add(one, b);
            // a hunk that doesn't get shorter is kept as it is
            if (one.size() >= hunk) one.assign(p, p + hunk);
            put(one.size() == hunk ? 4 : 0, 4);
            ones.push_back(std::move(one));
        }
        for (size_t k = 0; k < hunks; k++)
        {
            const Data& one = ones[k];
            const uint16_t crc = Crc16(data.data() + k * hunk, hunk);
            if (one.size() != hunk) put(one.size(), 24);
            put(crc, 16);
            plain_map.push_back(one.size() == hunk ? 4 : 0);
            Be(plain_map, one.size(), 3);
            Be(plain_map, head + body.size(), 6);
            Be(plain_map, crc, 2);
            Add(body, one);
        }
        Data stream((bits.size() + 7) / 8);
        for (size_t i = 0; i < bits.size(); i++) if (bits[i]) stream[i / 8] |= (uint8_t)(0x80 >> i % 8);
        Be(map, stream.size(), 4);
        Be(map, head, 6);
        Be(map, Crc16(plain_map.data(), plain_map.size()), 2);
        Add(map, Data{ 24, 0, 0, 0 });
        Add(map, stream);
    }
    Data out;
    Add(out, "MComprHD");
    Be(out, head, 4);
    Be(out, 5, 4);
    Be(out, packed ? Tag("cdzl") : 0, 4);
    Be(out, 0, 8);
    Be(out, 0, 4);
    Be(out, logical, 8);
    Be(out, packed ? head + body.size() : head, 8);
    const uint64_t text_at = head + body.size() + map.size();
    Be(out, texts.empty() ? 0 : text_at, 8);
    Be(out, hunk, 4);
    Be(out, unit, 4);
    out.resize(out.size() + 40, 0x5A);
    out.resize(out.size() + 20, parent ? 0x77 : 0);
    Add(out, packed ? body : map);
    Add(out, packed ? map : body);
    for (size_t k = 0; k < texts.size(); k++)
    {
        const uint64_t next = out.size() + 16 + texts[k].text.size() + 1;
        Be(out, texts[k].tag, 4);
        Be(out, 0x01000000 | (texts[k].text.size() + 1), 4);
        Be(out, k + 1 == texts.size() ? 0 : next, 8);
        Add(out, texts[k].text);
        out.push_back(0);
    }
    out.resize(out.size() + 8);
    return out;
}
// A sector (2048, 2336 or 2352 bytes) as a CHD keeps it: music big-endian, 2448 bytes
inline Data Frame(Data sector, bool swap, const Data& sub = {})
{
    if (swap) for (size_t i = 0; i + 1 < sector.size(); i += 2) std::swap(sector[i], sector[i + 1]);
    sector.resize(2352);
    Add(sector, sub);
    sector.resize(2448);
    return sector;
}

}   // namespace make_discs
