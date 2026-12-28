// SPDX-License-Identifier: GPL-3.0-or-later
// Small made-up PlayStation discs for recomparch_ps1_disc_test and recomparch_ps1_family_test, around whatever program a test has.
#pragma once

#include "../disc_test/make_discs.h"

namespace make_ps1_disc
{
using namespace make_discs;

inline Data Text(const std::string& s) { return { s.begin(), s.end() }; }

// ---- a volume: user sectors of 2048 bytes. Files lie in the root or in the one folder "GAME/"
struct File { std::string path; Data data; };
inline void Both(Data& to, uint32_t v, int bytes) { Le(to, v, bytes); Be(to, v, bytes); }
inline Data Record(const std::string& name, uint32_t first, uint32_t size, bool folder)
{
    Data r = { 0, 0 };
    Both(r, first, 4);
    Both(r, size, 4);
    r.resize(25);
    r.push_back(folder ? 2 : 0);
    r.resize(28);
    Both(r, 1, 2);
    r.push_back((uint8_t)name.size());
    Add(r, name);
    if (r.size() % 2) r.push_back(0);
    r[0] = (uint8_t)r.size();
    return r;
}
inline constexpr uint32_t kRoot = 18, kFolder = 19;
inline std::vector<Data> Volume(const std::vector<File>& files, const std::string& licence = "")
{
    std::vector<Data> s(20, Data(2048));
    std::copy(licence.begin(), licence.end(), s[4].begin());
    Data root = Record(std::string(1, '\0'), kRoot, 2048, true), folder = Record(std::string(1, '\0'), kFolder, 2048, true);
    Add(root, Record("\1", kRoot, 2048, true));
    Add(folder, Record("\1", kRoot, 2048, true));
    Add(root, Record("GAME", kFolder, 2048, true));
    for (const File& f : files)
    {
        const bool in = f.path.rfind("GAME/", 0) == 0;
        Add(in ? folder : root, Record((in ? f.path.substr(5) : f.path) + ";1", (uint32_t)s.size(), (uint32_t)f.data.size(), false));
        for (size_t n = 0; n < f.data.size(); n += 2048)
        {
            Data one(f.data.begin() + (std::ptrdiff_t)n, f.data.begin() + (std::ptrdiff_t)std::min(n + 2048, f.data.size()));
            one.resize(2048);
            s.push_back(std::move(one));
        }
    }
    Data v = { 1, 'C', 'D', '0', '0', '1', 1, 0 };
    v.resize(40, ' ');
    Add(v, "OWN DISC");
    v.resize(72, ' ');
    v.resize(156);
    Add(v, Record(std::string(1, '\0'), kRoot, 2048, true));
    v.resize(2048);
    s[16] = v;
    s[17] = { 255, 'C', 'D', '0', '0', '1', 1 };
    s[17].resize(2048);
    root.resize(2048);
    folder.resize(2048);
    s[kRoot] = root;
    s[kFolder] = folder;
    s.resize(s.size() + 160, Data(2048));   // (a disc is longer than its files)
    return s;
}
// a whole sector, Mode 2 Form 1, with its checksum (the correction codes are left at zero)
inline Data Whole(const Data& user, uint64_t n)
{
    Data d = Raw(n, 2);
    const uint8_t sub[8] = { 0, 0, 8, 0, 0, 0, 8, 0 };
    std::copy(sub, sub + 8, d.begin() + 16);
    std::copy(user.begin(), user.end(), d.begin() + 24);
    uint32_t c = 0;
    for (size_t i = 16; i < 2072; i++)
    {
        c ^= d[i];
        for (int bit = 0; bit < 8; bit++) c = c >> 1 ^ (c & 1 ? 0xD8018001u : 0);
    }
    for (int i = 0; i < 4; i++) d[2072 + (size_t)i] = (uint8_t)(c >> 8 * i);
    return d;
}
}   // namespace make_ps1_disc
