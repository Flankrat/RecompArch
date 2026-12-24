// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the hub looks at in a .vpk before it installs it: whether it is a PlayStation Vita program at all, its title, and whether its
// main program is encrypted. A .vpk is a plain zip (PKWARE's public APPNOTE.TXT says how one is laid out; packed files are RFC 1951's
// "deflate"). Only standard headers: the installer and the tests include this too. Every number in the file is checked before it is used.
//
// The layout of param.sfo and of the program file: as in tools/vita/container.py, which reads the whole of them when the game is built.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace vita
{
struct Bytes
{
    const uint8_t* data = nullptr;
    size_t size = 0;
    uint32_t At(size_t at, int bytes) const
    {
        uint32_t v = 0;
        for (int i = 0; i < bytes && at < size && at + (size_t)i < size; i++) v |= (uint32_t)data[at + (size_t)i] << (8 * i);
        return v;
    }
    Bytes From(size_t at, size_t length) const { return at <= size && length <= size - at ? Bytes{data + at, length} : Bytes{}; }
};

// The first `most` bytes (or fewer, if there are no more) of something packed with deflate. Empty: it is damaged
inline std::vector<uint8_t> Unpack(Bytes in, size_t most)
{
    struct Codes            // canonical Huffman codes: how many of each length, and the symbols in order
    {
        uint16_t count[16] = {}, symbol[288] = {};
        void Make(const uint8_t* lengths, int n)
        {
            std::fill(count, count + 16, (uint16_t)0);
            for (int i = 0; i < n; i++) count[lengths[i]]++;
            count[0] = 0;
            uint16_t next[16] = {};
            for (int k = 1; k < 16; k++) next[k] = (uint16_t)(next[k - 1] + count[k - 1]);
            for (int i = 0; i < n; i++)
                if (lengths[i]) symbol[next[lengths[i]]++] = (uint16_t)i;
        }
    };
    static constexpr uint16_t kLength[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr uint8_t kLengthBits[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr uint16_t kBack[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    std::vector<uint8_t> out;
    size_t at = 0;              // in bits
    bool good = true;
    const auto bits = [&](int n)
    {
        uint32_t v = 0;
        for (int i = 0; i < n; i++, at++)
        {
            if (at / 8 >= in.size) return good = false, 0u;
            v |= (uint32_t)(in.data[at / 8] >> (at % 8) & 1) << i;
        }
        return v;
    };
    const auto read = [&](const Codes& c)
    {
        int code = 0, first = 0, index = 0;
        for (int k = 1; k < 16 && good; k++)
        {
            code |= (int)bits(1);
            const int n = c.count[k];
            if (code - n < first) return (int)c.symbol[index + code - first];
            index += n, first = (first + n) << 1, code <<= 1;
        }
        return good = false, 0;
    };
    for (bool last = false; !last && good && out.size() < most;)
    {
        last = bits(1);
        const uint32_t kind = bits(2);
        if (kind == 0)
        {
            at = (at + 7) & ~(size_t)7;
            const uint32_t length = bits(16), check = bits(16);
            if (!good || (length ^ check) != 0xFFFF) return {};
            for (uint32_t i = 0; i < length && good && out.size() < most; i++) out.push_back((uint8_t)bits(8));
            continue;
        }
        if (kind == 3) return {};
        Codes letters, backs;
        uint8_t lengths[320] = {};
        if (kind == 1)
        {
            for (int i = 0; i < 288; i++) lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            letters.Make(lengths, 288);
            std::fill(lengths, lengths + 30, (uint8_t)5);
            backs.Make(lengths, 30);
        }
        else
        {
            static constexpr uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            const int many = (int)bits(5) + 257, far = (int)bits(5) + 1, some = (int)bits(4) + 4;
            if (many > 286 || far > 30) return {};
            for (int i = 0; i < some; i++) lengths[kOrder[i]] = (uint8_t)bits(3);
            Codes packed;
            packed.Make(lengths, 19);
            std::fill(lengths, lengths + 320, (uint8_t)0);
            for (int i = 0; i < many + far && good;)
            {
                const int s = read(packed);
                if (s < 16) { lengths[i++] = (uint8_t)s; continue; }
                if (s == 16 && !i) return {};
                const uint8_t value = s == 16 ? lengths[i - 1] : 0;
                int times = s == 16 ? 3 + (int)bits(2) : s == 17 ? 3 + (int)bits(3) : 11 + (int)bits(7);
                if (i + times > many + far) return {};
                while (times--) lengths[i++] = value;
            }
            letters.Make(lengths, many);
            backs.Make(lengths + many, far);
        }
        while (good && out.size() < most)
        {
            int s = read(letters);
            if (!good || s == 256) break;
            if (s < 256) { out.push_back((uint8_t)s); continue; }
            if ((s -= 257) >= 29) return {};
            uint32_t length = kLength[s] + bits(kLengthBits[s]);
            if ((s = read(backs)) >= 30) return {};
            const size_t back = kBack[s] + (size_t)bits(s < 4 ? 0 : s / 2 - 1);
            if (!good || back > out.size()) return {};
            while (length-- && out.size() < most) out.push_back(out[out.size() - back]);
        }
    }
    return good ? out : std::vector<uint8_t>{};
}

// The first `most` bytes of a file in a zip, by its name in small letters. False: it isn't there, or can't be read
inline bool FromZip(Bytes zip, const std::string& name, size_t most, std::vector<uint8_t>& out)
{
    // the list of files is named at the end, behind which there may be a comment of up to 65535 bytes
    size_t end = zip.size < 22 ? 0 : zip.size - 22;
    const size_t lowest = end > 65535 ? end - 65535 : 0;
    while (zip.At(end, 4) != 0x06054B50)
        if (end-- <= lowest) return false;
    size_t at = zip.At(end + 16, 4);
    for (uint32_t n = zip.At(end + 10, 2); n-- && zip.At(at, 4) == 0x02014B50;)
    {
        const uint32_t how = zip.At(at + 10, 2), packed = zip.At(at + 20, 4), length = zip.At(at + 28, 2), local = zip.At(at + 42, 4);
        const Bytes text = zip.From(at + 46, length);
        const bool same = text.data && length == name.size() && std::equal(name.begin(), name.end(), text.data, [](char a, uint8_t b) { return a == (b == '\\' ? '/' : b >= 'A' && b <= 'Z' ? (char)(b + 32) : (char)b); });
        if (!same)
        {
            at += 46 + (size_t)length + zip.At(at + 30, 2) + zip.At(at + 32, 2);
            continue;
        }
        if (zip.At(local, 4) != 0x04034B50) return false;
        const Bytes body = zip.From((size_t)local + 30 + zip.At((size_t)local + 26, 2) + zip.At((size_t)local + 28, 2), packed);
        if (!body.data || (how != 0 && how != 8)) return false;
        out = how ? Unpack(body, most) : std::vector<uint8_t>(body.data, body.data + std::min(most, body.size));
        return !out.empty();
    }
    return false;
}

// A text of param.sfo ("TITLE"), or ""
inline std::string SfoText(Bytes sfo, const std::string& key)
{
    if (sfo.At(0, 4) != 0x46535000) return "";
    const uint32_t keys = sfo.At(8, 4), values = sfo.At(12, 4), count = std::min(sfo.At(16, 4), 1024u);
    for (uint32_t n = 0; n < count; n++)
    {
        const size_t row = 20 + 16 * (size_t)n;
        const Bytes name = sfo.From((size_t)keys + sfo.At(row, 2), key.size() + 1);
        if (!name.data || name.data[key.size()] || !std::equal(key.begin(), key.end(), (const char*)name.data)) continue;
        const Bytes value = sfo.From((size_t)values + sfo.At(row + 12, 4), sfo.At(row + 4, 4));
        std::string text;
        for (size_t i = 0; i < value.size && value.data[i]; i++) text += (char)value.data[i];
        return text;
    }
    return "";
}

enum class PackageKind { Other, Encrypted, Fine };
// The main program, by its first 4096 bytes
inline PackageKind LookAtProgram(const std::vector<uint8_t>& program)
{
    const Bytes p{program.data(), program.size()};
    // a program file ("SCE"): how many pieces it has says the ELF inside, and a table says of each whether it is encrypted (2: no)
    if (p.At(0, 4) != 0x00454353 && p.At(0, 4) != 0x464C457F) return PackageKind::Other;
    if (p.At(0, 4) == 0x00454353)
    {
        const uint32_t elf = p.At(0x40, 4), table = p.At(0x58, 4), pieces = p.At((size_t)elf + 44, 2);
        for (uint32_t n = 0; n < pieces && (size_t)table + 32 * n + 32 <= p.size; n++)
            if (p.At((size_t)table + 32 * n + 24, 4) != 2) return PackageKind::Encrypted;
    }
    return PackageKind::Fine;
}
// Only the start of a large zip is here, and its list of files is at its end. But before each file its name and size stand once more: so one after the other,
// as far as that goes. False: nothing of a Vita program was among them
inline bool FromStart(Bytes start, std::vector<uint8_t>& program, std::vector<uint8_t>& sfo)
{
    bool theirs = false;
    for (size_t at = 0; at + 30 <= start.size && start.At(at, 4) == 0x04034B50;)
    {
        const uint32_t how = start.At(at + 8, 2), packed = start.At(at + 18, 4), length = start.At(at + 26, 2);
        const bool sizeBehind = start.At(at + 6, 2) & 8;                     // its size may only stand behind it
        const size_t body = at + 30 + length + start.At(at + 28, 2);
        std::string name;
        for (size_t i = 0; i < length && at + 30 + i < start.size; i++)
        {
            const char c = (char)start.data[at + 30 + i];
            name += c == '\\' ? '/' : c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
        }
        const bool main = name == "eboot.bin", about = name == "sce_sys/param.sfo";
        theirs |= main || name.rfind("sce_sys/", 0) == 0;
        if (body > start.size) break;
        if (main || about)
        {
            const size_t there = start.size - body;
            const Bytes in{start.data + body, packed ? std::min<size_t>(packed, there) : sizeBehind ? there : 0};
            const size_t most = main ? 0x1000 : 65536;
            (main ? program : sfo) = how == 8 ? Unpack(in, most) : how == 0 ? std::vector<uint8_t>(in.data, in.data + std::min(most, in.size)) : std::vector<uint8_t>{};
        }
        if (sizeBehind && !packed) break;
        at = body + packed;
        if (sizeBehind) at += start.At(at, 4) == 0x08074B50 ? 16 : 12;
    }
    return theirs;
}
// file: all of it, or the first bytes of one that is `whole` bytes long. (Of such a one it may stay open whether it is encrypted: then building it says so)
inline PackageKind LookAtPackage(Bytes file, std::string* title = nullptr, uint64_t whole = 0)
{
    std::vector<uint8_t> program, sfo;
    if (file.At(0, 4) != 0x04034B50) return PackageKind::Other;
    if (whole > file.size)
    {
        if (!FromStart(file, program, sfo)) return PackageKind::Other;
    }
    else if (!FromZip(file, "eboot.bin", 0x1000, program)) return PackageKind::Other;
    else if (title) FromZip(file, "sce_sys/param.sfo", 65536, sfo);
    const PackageKind kind = program.empty() ? PackageKind::Fine : LookAtProgram(program);
    if (kind != PackageKind::Fine || !title) return kind;
    *title = SfoText({sfo.data(), sfo.size()}, "TITLE");
    for (const char c : *title)
        if ((unsigned char)c < 32) { title->clear(); break; }           // (then the hub names it after its file)
    return kind;
}
}   // namespace vita
