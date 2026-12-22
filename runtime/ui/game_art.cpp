// SPDX-License-Identifier: GPL-3.0-or-later
// Banner pictures for the hub's game list (game_art.h).
#include "game_art.h"
#include "../install/install.h"
#include "../platform/platform.h"
#include "../gx/texture_decode.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>

#include <fstream>
#include <iterator>

namespace fs = std::filesystem;

namespace
{
fs::path ArtPath(const std::string& gameId) { return Platform_UserDir() / "library_art" / (gameId + ".rgba"); }

// A GameCube texture colour in the RGB5A3 format: opaque RGB555 when the top bit is set,
// else 3 bits of alpha and RGB444 (as Dolphin's TextureDecoder, and tools/game_icon.py)
void Rgb5a3(uint16_t v, uint8_t* out)
{
    auto x5 = [](uint32_t c) { return (uint8_t)(c << 3 | c >> 2); };
    if (v & 0x8000)
    {
        out[0] = x5((v >> 10) & 31);
        out[1] = x5((v >> 5) & 31);
        out[2] = x5(v & 31);
        out[3] = 255;
    }
    else
    {
        out[0] = (uint8_t)(((v >> 8) & 15) * 17);
        out[1] = (uint8_t)(((v >> 4) & 15) * 17);
        out[2] = (uint8_t)((v & 15) * 17);
        uint32_t a = (v >> 12) & 7;
        out[3] = (uint8_t)(a << 5 | a << 2 | a >> 1);
    }
}

// The kept picture file: width and height (little-endian 32-bit), then the RGBA8 rows
bool Save(const std::string& gameId, uint32_t w, uint32_t h, const std::vector<uint8_t>& rgba)
{
    std::error_code ec;
    fs::create_directories(ArtPath(gameId).parent_path(), ec);
    std::ofstream f(ArtPath(gameId), std::ios::binary | std::ios::trunc);
    uint32_t head[2] = { w, h };
    f.write((const char*)head, sizeof(head));
    f.write((const char*)rgba.data(), (std::streamsize)rgba.size());
    return (bool)f;
}

// GameCube game IDs start with G (retail), D (demo discs) or P (some promotional discs);
// Wii discs with R or S
bool IsGameCube(const std::string& gameId) { return !gameId.empty() && (gameId[0] == 'G' || gameId[0] == 'D' || gameId[0] == 'P'); }
bool IsWii(const std::string& gameId) { return !gameId.empty() && (gameId[0] == 'R' || gameId[0] == 'S'); }

bool FromBanner(const std::string& gameId, const std::vector<uint8_t>& bnr)
{
    uint32_t w, h;
    std::vector<uint8_t> rgba;
    bool ok = IsGameCube(gameId) ? GameArt_DecodeBanner(bnr, w, h, rgba)
                                 : GameArt_DecodeWiiIcon(bnr, gameId.size() > 3 && gameId[3] == 'J', w, h, rgba);
    return ok && Save(gameId, w, h, rgba);
}

uint32_t Be32(const std::vector<uint8_t>& d, size_t o) { return o + 4 <= d.size() ? (uint32_t)d[o] << 24 | d[o + 1] << 16 | d[o + 2] << 8 | d[o + 3] : 0; }
uint16_t Be16(const std::vector<uint8_t>& d, size_t o) { return o + 2 <= d.size() ? (uint16_t)(d[o] << 8 | d[o + 1]) : 0; }

// What a banner may unpack to, over all its files and pictures together. Real ones are a few hundred
// KB; without a limit a small damaged file whose entries all name the same bytes, or a picture list
// that repeats one picture, takes all the memory there is.
constexpr size_t kMaxArchiveBytes = 64u << 20;
constexpr size_t kMaxPicturePixels = 16u << 20;
constexpr size_t kMaxNameLength = 255, kMaxPathLength = 1024;

// A U8 archive's files by path (Wii banners and icons; as game_icon.py u8_files); none at all
// for one that goes past those limits
std::map<std::string, std::vector<uint8_t>> U8Files(const std::vector<uint8_t>& d)
{
    std::map<std::string, std::vector<uint8_t>> out;
    if (d.size() < 32 || Be32(d, 0) != 0x55AA382D) return out;
    uint32_t root = Be32(d, 4);
    uint32_t count = Be32(d, root + 8);
    size_t names = root + 12ull * count;
    if (count == 0 || names > d.size()) return out;
    size_t unpacked = 0;
    std::vector<std::pair<uint32_t, std::string>> dirs{ { count, "" } };   // (end index, path)
    for (uint32_t i = 1; i < count; i++)
    {
        while (!dirs.empty() && i >= dirs.back().first) dirs.pop_back();
        size_t e = root + 12ull * i;
        uint32_t kind = Be32(d, e), a = Be32(d, e + 4), b = Be32(d, e + 8);
        size_t no = names + (kind & 0xFFFFFF);
        std::string name;
        for (size_t k = no; k < d.size() && d[k]; k++)
        {
            if (name.size() >= kMaxNameLength) return {};
            name += (char)d[k];
        }
        std::string path = dirs.empty() || dirs.back().second.empty() ? name : dirs.back().second + "/" + name;
        if (path.size() > kMaxPathLength) return {};
        if (kind >> 24)
            dirs.push_back({ b, path });
        else if ((size_t)a + b <= d.size())
        {
            unpacked += b;
            if (unpacked > kMaxArchiveBytes) return {};
            out[path].assign(d.begin() + a, d.begin() + a + b);
        }
    }
    return out;
}

// Nintendo LZ77 ("LZ10": 0x10, 24-bit size; a flag byte per 8 blocks, high bit first: a 0 is
// one byte, a 1 a back-reference of length - 3 / distance - 1), as tools/lz.py
std::vector<uint8_t> Lz10(const std::vector<uint8_t>& d, size_t start)
{
    std::vector<uint8_t> out;
    if (d.size() < start + 4 || d[start] != 0x10) return out;
    size_t size = d[start + 1] | d[start + 2] << 8 | d[start + 3] << 16, p = start + 4;
    if (size > (64u << 20)) return {};
    out.reserve(size);
    while (out.size() < size && p < d.size())
    {
        uint8_t flags = d[p++];
        for (int bit = 7; bit >= 0 && out.size() < size; bit--)
        {
            if (flags >> bit & 1)
            {
                if (p + 1 >= d.size()) return {};
                size_t len = (d[p] >> 4) + 3, dist = ((d[p] & 15) << 8 | d[p + 1]) + 1;
                p += 2;
                if (dist > out.size()) return {};
                for (size_t k = 0; k < len; k++) out.push_back(out[out.size() - dist]);
            }
            else if (p < d.size())
                out.push_back(d[p++]);
        }
    }
    return out;
}

// A Wii banner part without its IMD5 header and LZ77 compression (game_icon.py unwrap)
std::vector<uint8_t> Unwrap(std::vector<uint8_t> d)
{
    if (d.size() > 0x20 && !memcmp(d.data(), "IMD5", 4)) d.erase(d.begin(), d.begin() + 0x20);
    if (d.size() > 4 && !memcmp(d.data(), "LZ77", 4)) d = Lz10(d, 4);
    return d;
}

struct Picture { uint32_t w = 0, h = 0; std::vector<uint8_t> rgba; };

// The images of a TPL file, decoded with the GPU texture decoder (gx/texture_decode.h).
// pixelsLeft: what the banner's pictures may still take (kMaxPicturePixels for all of them)
std::vector<Picture> TplImages(const std::vector<uint8_t>& d, size_t& pixelsLeft)
{
    std::vector<Picture> out;
    if (Be32(d, 0) != 0x0020AF30) return out;
    uint32_t n = Be32(d, 4), table = Be32(d, 8);
    for (uint32_t i = 0; i < n && i < 64; i++)
    {
        uint32_t imgOff = Be32(d, table + 8 * i), palOff = Be32(d, table + 8 * i + 4);
        uint32_t h = Be16(d, imgOff), w = Be16(d, imgOff + 2), fmt = Be32(d, imgOff + 4), off = Be32(d, imgOff + 8);
        if (!w || !h || w > 1024 || h > 1024 || fmt > 14) continue;
        if ((size_t)off + GXTex_Size(fmt, w, h) > d.size()) continue;
        const uint8_t* tlut = nullptr;
        std::vector<uint8_t> palette;
        uint32_t tlutFmt = 0;
        if (palOff)
        {
            tlutFmt = Be32(d, palOff + 4);
            uint32_t palData = Be32(d, palOff + 8);
            if (palData < d.size())
            {
                // (the decoder takes any index a texel can name, up to 16384 entries of 2 bytes: a
                // palette the file cuts short is filled up with zeros, or it reads past the file)
                const size_t want = fmt == TF_C4 ? 16 * 2 : fmt == TF_C8 ? 256 * 2 : 16384 * 2;
                palette.assign(d.begin() + palData, d.begin() + palData + std::min(want, d.size() - palData));
                palette.resize(want);
                tlut = palette.data();
            }
        }
        if ((fmt == TF_C4 || fmt == TF_C8 || fmt == TF_C14X2) && !tlut) continue;
        if ((size_t)w * h > pixelsLeft) break;
        pixelsLeft -= (size_t)w * h;
        Picture p;
        p.w = w;
        p.h = h;
        p.rgba.resize((size_t)w * h * 4);
        GXTex_Decode((uint32_t*)p.rgba.data(), d.data() + off, w, h, fmt, tlut, tlutFmt);
        out.push_back(std::move(p));
    }
    return out;
}
}   // namespace

bool GameArt_DecodeBanner(const std::vector<uint8_t>& bnr, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba)
{
    // "BNR1" (one language) / "BNR2" (six): the picture at 0x20 either way, 4x4 tiles of RGB5A3
    const size_t kOff = 0x20, kW = 96, kH = 32;
    if (bnr.size() < kOff + kW * kH * 2 || bnr[0] != 'B' || bnr[1] != 'N' || bnr[2] != 'R') return false;
    width = kW;
    height = kH;
    rgba.assign(kW * kH * 4, 0);
    const uint8_t* p = bnr.data() + kOff;
    for (size_t ty = 0; ty < kH; ty += 4)
        for (size_t tx = 0; tx < kW; tx += 4)
            for (size_t y = 0; y < 4; y++)
                for (size_t x = 0; x < 4; x++, p += 2)
                    Rgb5a3((uint16_t)(p[0] << 8 | p[1]), &rgba[((ty + y) * kW + tx + x) * 4]);
    return true;
}

bool GameArt_DecodeWiiIcon(const std::vector<uint8_t>& bnr, bool japan, uint32_t& width, uint32_t& height,
                           std::vector<uint8_t>& rgba)
{
    if (bnr.size() < 0x640 || memcmp(bnr.data() + 0x40, "IMET", 4) != 0) return false;
    auto banner = U8Files(std::vector<uint8_t>(bnr.begin() + 0x600, bnr.end()));
    auto it = banner.find("meta/icon.bin");
    if (it == banner.end()) return false;
    auto icon = U8Files(Unwrap(it->second));
    // the icon's pictures, scored as tools/game_icon.py does: a texture named "logo" (not its
    // shadow) for the release's region first, then the number of colours times the size
    size_t pixelsLeft = kMaxPicturePixels;
    long long bestScore = -1;
    Picture best;
    for (auto& [name, data] : icon)
    {
        std::string low = name.substr(name.find_last_of('/') + 1);
        std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        if (low.size() < 4 || low.compare(low.size() - 4, 4, ".tpl") != 0) continue;
        std::string stem = low.substr(0, low.size() - 4);
        bool logo = low.find("logo") != std::string::npos && low.find("sdw") == std::string::npos &&
                    low.find("shadow") == std::string::npos;
        bool jp = stem.find("_j") != std::string::npos || (!stem.empty() && stem.back() == 'j');
        bool regionOk = logo ? jp == japan : true;
        for (Picture& p : TplImages(data, pixelsLeft))
        {
            std::set<uint32_t> colours;
            for (size_t k = 0; k + 3 < p.rgba.size(); k += 4)
                if (p.rgba[k + 3] > 128) colours.insert(p.rgba[k] | p.rgba[k + 1] << 8 | p.rgba[k + 2] << 16);
            long long score = (long long)(logo * 2 + regionOk) * 1000000000LL +
                              (long long)colours.size() * std::min<long long>((long long)p.w * p.h, 128 * 96);
            if (score > bestScore)
            {
                bestScore = score;
                best = std::move(p);
            }
        }
    }
    if (bestScore < 0) return false;
    width = best.w;
    height = best.h;
    rgba = std::move(best.rgba);
    return true;
}

std::string GameArt_Url(const std::string& gameId)
{
    std::error_code ec;
    fs::path p = ArtPath(gameId);
    if (gameId.empty() || !fs::exists(p, ec)) return {};
    std::u8string u = p.u8string();
    return "file:" + std::string(u.begin(), u.end());
}

bool GameArt_FromInstall(const std::string& gameId, const fs::path& data)
{
    std::error_code ec;
    if (!IsGameCube(gameId) && !IsWii(gameId)) return false;
    if (fs::exists(ArtPath(gameId), ec)) return true;
    const fs::path banner = data / "files" / "opening.bnr";
    std::ifstream f(banner, std::ios::binary);
    if (!f || !fs::is_regular_file(banner, ec)) return false;   // (a folder opens as a file on Linux, and reading it throws)
    std::vector<uint8_t> bnr((std::istreambuf_iterator<char>(f)), {});
    return FromBanner(gameId, bnr);
}

bool GameArt_FromImage(const std::string& gameId, const fs::path& image)
{
    std::error_code ec;
    if (!IsGameCube(gameId) && !IsWii(gameId)) return false;
    if (fs::exists(ArtPath(gameId), ec)) return true;
    // (a Wii banner is a few hundred KB; reading it needs the Wii common key)
    std::vector<uint8_t> bnr;
    return Install_ReadDiscFile(image, "opening.bnr", bnr, 4u << 20) && FromBanner(gameId, bnr);
}
