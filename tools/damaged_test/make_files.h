// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Small made-up files for recomparch_damaged_test and recomparch_fuzz: Xbox discs and programs,
// Wii banners, GameCube saves. No game's data. (Put() needs tools/test_harness/test_harness.h)
#include "gx/texture_decode.h"
#include "hw/gci_folder.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

inline void Le32(Bytes& b, size_t at, uint32_t v) { for (int i = 0; i < 4; i++) b[at + i] = (uint8_t)(v >> (8 * i)); }
inline void Be32(Bytes& b, size_t at, uint32_t v) { for (int i = 0; i < 4; i++) b[at + i] = (uint8_t)(v >> (24 - 8 * i)); }
inline void Be16(Bytes& b, size_t at, uint16_t v) { b[at] = (uint8_t)(v >> 8); b[at + 1] = (uint8_t)v; }
inline void Put(const fs::path& p, const Bytes& b) { WriteHostFile(p, std::string_view((const char*)b.data(), b.size())); }

// ---- Xbox discs and programs
constexpr size_t kSector = 2048;
struct Entry { std::string name; uint32_t sector, size; bool dir; };

inline void PutDirectory(Bytes& image, uint32_t sector, const std::vector<Entry>& entries)
{
    size_t at = sector * kSector;
    for (size_t i = 0; i < entries.size(); i++)
    {
        const Entry& e = entries[i];
        const size_t next = (at + 14 + e.name.size() + 3) & ~size_t(3);
        image[at] = image[at + 1] = 0;
        const uint16_t right = i + 1 < entries.size() ? (uint16_t)((next - sector * kSector) / 4) : 0;
        image[at + 2] = (uint8_t)right;
        image[at + 3] = (uint8_t)(right >> 8);
        Le32(image, at + 4, e.sector);
        Le32(image, at + 8, e.size);
        image[at + 12] = e.dir ? 0x10 : 0;
        image[at + 13] = (uint8_t)e.name.size();
        memcpy(&image[at + 14], e.name.data(), e.name.size());
        at = next;
    }
}
inline Bytes XboxImage(uint32_t sectors)
{
    Bytes image(sectors * kSector);
    memcpy(&image[32 * kSector], "MICROSOFT*XBOX*MEDIA", 20);
    memcpy(&image[32 * kSector + 0x7EC], "MICROSOFT*XBOX*MEDIA", 20);
    Le32(image, 32 * kSector + 20, 33);
    Le32(image, 32 * kSector + 24, kSector);
    return image;
}
// File names a disc may have outside ASCII: Japanese in UTF-8, an emoji, Latin-1 and Shift JIS bytes,
// and UTF-8 that is cut off, too long for its character, half a UTF-16 pair, or past the last character
inline const char* const kOddNames[] = { "\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0.bin", "\xF0\x9F\x8E\xAE.bin", "Pok\xE9mon.bin",
                                         "\x82\x93\x82\x94.bin", "cut\xE3\x82", "long\xC0\xAF.bin", "half\xED\xA0\x80.bin",
                                         "past\xF4\x90\x80\x80.bin" };
inline Bytes Xex(uint32_t infoOffset)
{
    Bytes x(0x200);
    memcpy(x.data(), "XEX2", 4);
    Be32(x, 0x14, 1);
    Be32(x, 0x18, 0x00040006);
    Be32(x, 0x1C, infoOffset);
    Be32(x, 0x100 + 0x0C, 0x12345678);
    return x;
}
inline Bytes Xbe(uint32_t base, uint32_t cert)
{
    Bytes x(0x400);
    memcpy(x.data(), "XBEH", 4);
    Le32(x, 0x104, base);
    Le32(x, 0x118, cert);
    Le32(x, 0x200 + 8, 0x9ABCDEF0);
    return x;
}

// ---- Wii banners
struct U8File { std::string name; uint32_t at, size; };
inline Bytes U8(const std::vector<U8File>& files, const Bytes& data, uint32_t* dataAt = nullptr)
{
    std::string names(1, '\0');
    std::vector<uint32_t> nameAt;
    for (const U8File& f : files)
    {
        nameAt.push_back((uint32_t)names.size());
        names += f.name + '\0';
    }
    const uint32_t count = (uint32_t)files.size() + 1, root = 0x20;
    const uint32_t start = root + 12 * count + (uint32_t)names.size();
    Bytes b(start);
    Be32(b, 0, 0x55AA382D);
    Be32(b, 4, root);
    Be32(b, root, 0x01000000);
    Be32(b, root + 8, count);
    for (uint32_t i = 1; i < count; i++)
    {
        const U8File& f = files[i - 1];
        const bool folder = f.name.back() == '/';
        Be32(b, root + 12 * i, (folder ? 0x01000000u : 0u) | nameAt[i - 1]);
        Be32(b, root + 12 * i + 4, folder ? 0 : start + f.at);
        Be32(b, root + 12 * i + 8, folder ? f.at : f.size);
    }
    memcpy(&b[root + 12 * count], names.data(), names.size());
    b.insert(b.end(), data.begin(), data.end());
    if (dataAt) *dataAt = start;
    return b;
}
// one picture of format fmt whose palette has palBytes bytes at the very end of the file
inline Bytes Tpl(uint32_t fmt, uint16_t w, uint16_t h, size_t palBytes, uint32_t pictures = 1)
{
    const uint32_t table = 12, image = table + 8, pal = image + 0x24, texels = pal + 12;
    const uint32_t size = GXTex_Size(fmt, w, h);
    Bytes b(texels + size + palBytes);
    Be32(b, 0, 0x0020AF30);
    Be32(b, 4, pictures);
    Be32(b, 8, table);
    Be32(b, table, image);
    Be32(b, table + 4, pal);
    Be16(b, image, h);
    Be16(b, image + 2, w);
    Be32(b, image + 4, fmt);
    Be32(b, image + 8, texels);
    Be32(b, pal + 4, 2);   // RGB5A3
    Be32(b, pal + 8, (uint32_t)(texels + size));
    for (uint32_t i = 0; i < size; i++) b[texels + i] = (uint8_t)(i * 37 + 0xC1);   // (every index)
    for (size_t i = 0; i < palBytes; i++) b[texels + size + i] = (uint8_t)(0x80 | i);
    return b;
}
inline Bytes Banner(const Bytes& icon)
{
    // meta/icon.bin in the outer archive, behind the IMET header
    Bytes b(0x600);
    memcpy(&b[0x40], "IMET", 4);
    // ("meta" is a folder up to entry 3)
    std::string names = std::string("\0meta\0icon.bin\0", 15);
    const uint32_t root = 0x20, count = 3, start = root + 12 * count + (uint32_t)names.size();
    Bytes a(start);
    Be32(a, 0, 0x55AA382D);
    Be32(a, 4, root);
    Be32(a, root, 0x01000000);
    Be32(a, root + 8, count);
    Be32(a, root + 12, 0x01000001);
    Be32(a, root + 20, count);
    Be32(a, root + 24, 6);
    Be32(a, root + 28, start);
    Be32(a, root + 32, (uint32_t)icon.size());
    memcpy(&a[root + 36], names.data(), names.size());
    a.insert(a.end(), icon.begin(), icon.end());
    a.insert(a.begin(), b.begin(), b.end());
    a.resize(std::max<size_t>(a.size(), 0x640));
    return a;
}

// ---- GameCube saves
inline gci::File Save(const char* id6, const char* name)
{
    gci::File f;
    memcpy(f.entry.data(), id6, 6);
    memcpy(f.entry.data() + 8, name, strlen(name));
    f.entry[0x39] = 1;
    f.data.assign(gci::kBlockSize, 0x5A);
    return f;
}
