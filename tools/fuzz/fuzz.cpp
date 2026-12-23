// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_fuzz: random damage for the runtime's readers of files a stranger may have made (fuzz.h).
//
// With libFuzzer (long runs; -DRECOMP_LIBFUZZER -fsanitize=fuzzer,address,undefined):
//   RECOMP_FUZZ_TARGET=<name> ./recomparch_fuzz_long <corpus folder> [libFuzzer's options]
// Its own driver (CI: the CMake target recomparch_fuzz), the same changes for the same seed number:
//   recomparch_fuzz [--seconds N] [--seed N] [--inputs N] [target ...]
//                                                            all targets, N seconds together (20), or
//                                                            N inputs each, however long they take
//   recomparch_fuzz --file <target> <file> ...               one input again
// The seed number is 1 unless given, so every run makes the same inputs in the same order; the time
// decides how many of them, so a faster computer gets further. Both are printed: a failure names the
// seed and the input's number, and --seed N --inputs N <target> goes exactly that far again.
//   recomparch_fuzz --seeds <folder>                         writes each target's good files
// The seeds are small good files made here; no game's data.
#include "fuzz.h"

#include "gecko/gecko_engine.h"
#include "gx/fifo_file.h"
#include "gx/gfx.h"
#include "gx/graphics_mods.h"
#include "gx/hires.h"
#include "gx/texture_decode.h"
#include "game.h"
#include "hw/hw.h"
#include "install/player_key.h"
#include "install/xbox_disc.h"
#include "install/xex_plain.h"
#include "ios/disc.h"
#include "mods/code_mods.h"
#include "mods/gamebanana.h"
#include "mods/patch_apply.h"
#include "net/http.h"
#include "log.h"
#include "platform/image.h"
#include "platform/utf8_path.h"
#include "save_import.h"
#include "steam_shortcuts.h"
#include "ui/game_art.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>

#ifndef _WIN32
#include <unistd.h>
#define RECOMP_FUZZ_PID() getpid()
#else
#include <process.h>
#define RECOMP_FUZZ_PID() _getpid()
#endif

void Log_Write(int, const std::string&) {}   // (the text was made by then: a bad format shows)
void WriteHostFile(const std::filesystem::path& where, std::string_view bytes)
{
    std::error_code ec;
    std::filesystem::create_directories(where.parent_path(), ec);
    std::ofstream(where, std::ios::binary | std::ios::trunc).write(bytes.data(), (std::streamsize)bytes.size());
}
std::string ReadHostFile(const std::filesystem::path& where)
{
    std::ifstream f(where, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

#define STAND_INS_FOR_FUZZ
#include "../damaged_test/stand_ins.h"
#include "../damaged_test/make_files.h"

// ---- more stand-ins (what mods.cpp, hires.cpp, disc.cpp and gamebanana.cpp call)
const GameInfo* Game_Current() { return nullptr; }
bool GameFolder_PerGame() { return true; }
const GameRelease* Release_Find(const std::string&) { return nullptr; }
const GameRelease* const kReleases[] = { nullptr };
const size_t kReleaseCount = 0;
std::filesystem::path Platform_DolphinTextureDir() { return {}; }
void Tas_OnFileRead(const std::string&) {}
bool Http_Get(const std::string&, std::string&, std::string&, HttpProgress*) { return false; }
bool Platform_ReplaceFile(const std::string& from, const std::string& to)
{
    std::error_code ec;
    fs::rename(fs::path(from), fs::path(to), ec);
    return !ec;
}
void Image_Init() {}
bool Image_Decode(const void*, size_t, uint32_t&, uint32_t&, std::vector<uint8_t>&) { return false; }
bool Image_LoadPNG(const std::filesystem::path&, uint32_t&, uint32_t&, std::vector<uint8_t>&) { return false; }
bool Image_SavePNG(const std::filesystem::path&, uint32_t, uint32_t, const uint32_t*) { return false; }

static volatile uint8_t s_sink;
static void Touch(const void* p, size_t n)   // reads it all, so a short buffer shows
{
    uint8_t x = 0;
    for (size_t i = 0; i < n; i++) x ^= ((const uint8_t*)p)[i];
    s_sink = x;
}
const GfxCaps& Gfx_Caps()
{
    static const GfxCaps caps = [] { GfxCaps c{}; c.bcTextures = true; return c; }();
    return caps;
}
void Gfx_Release(GfxTexture* t) { if (t && t->refs.fetch_sub(1) == 1) delete t; }
GfxTexture* Gfx_CreateLayered(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, GfxFormat format, uint32_t, const void* const* data)
{
    for (uint32_t layer = 0; layer < layers; layer++)
        for (uint32_t l = 0; data && l < levels; l++)
        {
            const size_t lw = std::max(w >> l, 1u), lh = std::max(h >> l, 1u);
            const size_t n = format == GfxFormat::RGBA8 ? lw * lh * 4
                                                        : (lw + 3) / 4 * ((lh + 3) / 4) * (format == GfxFormat::BC1 ? 8 : 16);
            if (const void* p = data[(size_t)layer * levels + l]) Touch(p, n);
        }
    return new GfxTexture;
}
GfxTexture* Gfx_CreateTexture(uint32_t w, uint32_t h, uint32_t levels, GfxFormat format, uint32_t flags, const void* const* data)
{
    return Gfx_CreateLayered(w, h, (flags & GfxTex_GenerateMips) ? 1 : levels, 1, format, flags, data);
}

fs::path FuzzDir() { return s_root; }

namespace
{
std::string Text(const uint8_t* d, size_t n) { return std::string((const char*)d, n); }
Bytes FromText(const std::string& s) { return Bytes(s.begin(), s.end()); }
Bytes Copy(const uint8_t* d, size_t n) { return Bytes(d, d + n); }

// ---- patches: the first byte picks the format; the checksum of the damaged patch is made right,
// or almost nothing would get past it
const Bytes& PatchSource()
{
    static const Bytes s = [] { Bytes b(4096); for (size_t i = 0; i < b.size(); i++) b[i] = (uint8_t)(i * 7 + (i >> 8)); return b; }();
    return s;
}
void RunPatch(const uint8_t* d, size_t n)
{
    if (!n) return;
    static const PatchFormat formats[] = { PatchFormat::Bps, PatchFormat::Ups, PatchFormat::Ips, PatchFormat::Vcdiff };
    const PatchFormat format = formats[d[0] & 3];
    Bytes patch = Copy(d + 1, n - 1), out;
    if (patch.size() >= 4 && (format == PatchFormat::Bps || format == PatchFormat::Ups))
        Le32(patch, patch.size() - 4, Patch_Crc32(patch.data(), patch.size() - 4));
    std::string error;
    PatchVectorOutput to(out);
    if (Patch_Apply(format, patch, PatchSource().data(), PatchSource().size(), to, error, 64 << 20)) Touch(out.data(), out.size());
}
void Number(Bytes& b, uint64_t v)   // byuu's variable-length numbers (BPS and UPS)
{
    for (;;)
    {
        const uint8_t x = v & 0x7F;
        v >>= 7;
        if (!v) { b.push_back(0x80 | x); return; }
        b.push_back(x);
        v--;
    }
}
std::vector<Bytes> PatchSeeds()
{
    const Bytes& src = PatchSource();
    Bytes dst = src;
    for (size_t i = 100; i < 160; i++) dst[i] ^= 0x55;
    dst.insert(dst.end(), 300, 0x11);
    auto tail = [&](Bytes& b) {
        const size_t at = b.size();
        b.resize(at + 12);
        Le32(b, at, Patch_Crc32(src.data(), src.size()));
        Le32(b, at + 4, Patch_Crc32(dst.data(), dst.size()));
    };
    Bytes bps = FromText(std::string(1, '\0') + "BPS1");
    Number(bps, src.size());
    Number(bps, dst.size());
    Number(bps, 0);
    auto action = [&](int kind, uint64_t length) { Number(bps, (length - 1) << 2 | (uint64_t)kind); };
    action(0, 100);                                                       // the source where it is
    action(1, 60);
    bps.insert(bps.end(), dst.begin() + 100, dst.begin() + 160);          // new bytes
    action(2, 3936);
    Number(bps, 160 << 1);                                                // the source from a place
    action(1, 1);
    bps.push_back(0x11);
    action(3, 299);
    Number(bps, 4096 << 1);                                               // the output so far, repeated
    tail(bps);
    Bytes ups = FromText(std::string(1, '\1') + "UPS1");
    Number(ups, src.size());
    Number(ups, dst.size());
    Number(ups, 100);
    ups.insert(ups.end(), 60, 0x55);
    ups.push_back(0);
    Number(ups, 4096 - 161);
    ups.insert(ups.end(), 300, 0x11);
    ups.push_back(0);
    tail(ups);
    const Bytes ips = FromText(std::string("\2PATCH\0\0\5\0\3abc\0\0\x20\0\0\0\x10zEOF\0\x10\0", 28));
    std::vector<Bytes> seeds = { bps, ups, ips };
    for (const char* secondary : { "", "lzma", "djw" })
    {
        Bytes p;
        std::string error;
        if (!Patch_MakeVcdiff(src, dst, secondary, p, error)) continue;
        p.insert(p.begin(), 3);
        seeds.push_back(p);
    }
    return seeds;
}

// ---- GameCube memory cards: the input is the card's first five blocks (header, both
// directories, both tables) with their checksums made right, then the saves' blocks
constexpr size_t kCard = 512 << 10;   // 4 Mbit
void RunCard(const uint8_t* d, size_t n)
{
    Bytes card(kCard, 0xFF);
    memcpy(card.data(), d, std::min(n, card.size()));
    for (int i = 1; i <= 2; i++) gci::Checksum(&card[i * gci::kBlockSize], 0x1FFC, &card[i * gci::kBlockSize + 0x1FFC]);
    for (int i = 3; i <= 4; i++) gci::Checksum(&card[i * gci::kBlockSize + 4], 0x1FFC, &card[i * gci::kBlockSize]);
    std::vector<gci::File> files;
    std::vector<std::string> notes;
    if (gci::ReadCard(card.data(), card.size(), files, notes))
        gci::WriteCard(card.data(), card.size(), files, notes);
}
std::vector<Bytes> CardSeeds()
{
    Bytes card(kCard, 0xFF);
    uint8_t flash[12] = {};
    gci::FormatCard(card.data(), card.size(), 4, flash);
    std::vector<std::string> notes;
    gci::File big = Save("GZZE01", "big");
    big.entry[0x39] = 3;
    big.data.resize(3 * gci::kBlockSize, 1);
    gci::WriteCard(card.data(), card.size(), { Save("GZZE01", "one"), big, Save("GYYE01", "two") }, notes);
    card.resize(5 * gci::kBlockSize);
    return { card };
}

// ---- one save file, brought in with the Save Manager
void RunSave(const uint8_t* d, size_t n)
{
    std::error_code ec;
    fs::remove_all(s_root / "save", ec);
    const Bytes b = Copy(d, n);
    gci::File f;
    std::string why;
    if (gci::ParseSaveFile(b, f, why)) Touch(f.data.data(), f.data.size());
    const fs::path in = s_root / "save" / "in" / "x.gci";
    Put(in, b);
    SaveImport_All(in, {}, false, s_root / "save" / "box" / "saves_waiting");
    for (const auto& e : fs::recursive_directory_iterator(s_root / "save", ec))
    {
        const std::string rel = e.path().lexically_relative(s_root / "save").generic_string();
        if (rel == "in" || rel == "box" || rel.starts_with("in/x.gci") || rel.starts_with("box/saves_waiting")) continue;
        printf("written outside: %s\n", rel.c_str());
        abort();
    }
}
std::vector<Bytes> SaveSeeds()
{
    const gci::File f = Save("GZZE01", "save");
    Bytes gcs(0x110), sav(0x80);
    memcpy(gcs.data(), "GCSAVE", 6);
    memcpy(sav.data(), "DATELGC_SAVE", 12);
    const Bytes b = f.Bytes();
    gcs.insert(gcs.end(), b.begin(), b.end());
    sav.insert(sav.end(), b.begin(), b.end());
    return { b, gcs, sav };
}

// ---- Wii banners (opening.bnr) and GameCube ones
void RunBanner(const uint8_t* d, size_t n)
{
    const Bytes b = Copy(d, n);
    uint32_t w = 0, h = 0;
    Bytes rgba;
    if (GameArt_DecodeBanner(b, w, h, rgba) && rgba.size() < (size_t)w * h * 4) abort();
    rgba.clear();
    if (GameArt_DecodeWiiIcon(b, n & 1, w, h, rgba) && rgba.size() < (size_t)w * h * 4) abort();
}
std::vector<Bytes> BannerSeeds()
{
    std::vector<Bytes> out;
    for (uint32_t fmt : { 0u, 5u, 6u, 8u, 9u, 10u, 14u })
    {
        const Bytes tpl = Tpl(fmt, 16, 16, fmt == 8 ? 32 : fmt == 9 ? 512 : 0);
        out.push_back(Banner(U8({ { "logo.tpl", 0, (uint32_t)tpl.size() } }, tpl)));
    }
    Bytes gc(0x1960);
    memcpy(gc.data(), "BNR1", 4);
    out.push_back(gc);
    return out;
}

// ---- Xbox / Xbox 360 discs and programs
void RunXbox(const uint8_t* d, size_t n)
{
    const fs::path file = s_root / "x.iso", dest = s_root / "xbox" / "out";
    std::error_code ec;
    fs::remove_all(s_root / "xbox", ec);
    // (the volume starts at sector 32: the input goes there, or it would be mostly zeros)
    Bytes image(32 * kSector);
    if (n && !(d[0] & 1)) image.insert(image.end(), d + 1, d + n);
    else image = Copy(d + !!n, n ? n - 1 : 0);
    Put(file, image);
    XboxTitle t;
    std::string error;
    XboxDisc_ReadTitle(file, t, error);
    InstallProgress progress;
    bool canceled = false;
    if (XboxDisc_Is(file)) XboxDisc_Extract(file, dest, progress, error, canceled);
    for (const auto& e : fs::directory_iterator(s_root / "xbox", ec))
        if (e.path().filename() != "out") { printf("written outside\n"); abort(); }
}
std::vector<Bytes> XboxSeeds()
{
    Bytes image = XboxImage(40);
    PutDirectory(image, 33, { { "default.xex", 34, 0x200, false }, { "media", 35, kSector, true }, { "z.bin", 36, 5, false } });
    memcpy(&image[34 * kSector], Xex(0x100).data(), 0x200);
    PutDirectory(image, 35, { { "a.bin", 36, 5, false } });
    image.erase(image.begin(), image.begin() + 32 * kSector);
    image.insert(image.begin(), 0);
    Bytes xex = Xex(0x100), xbe = Xbe(0x10000, 0x10200);
    xex.insert(xex.begin(), 1);
    xbe.insert(xbe.begin(), 1);
    // names in UTF-8 and ones that are not
    Bytes named = XboxImage(40);
    std::vector<Entry> odd = { { "default.xex", 34, 0x200, false }, { "a.\x99in", 36, 5, false } };
    for (const char* n : kOddNames) odd.push_back({ n, 36, 5, false });
    PutDirectory(named, 33, odd);
    memcpy(&named[34 * kSector], Xex(0x100).data(), 0x200);
    named.erase(named.begin(), named.begin() + 32 * kSector);
    named.insert(named.begin(), 0);
    return { image, xex, xbe, named };
}
void RunXex(const uint8_t* d, size_t n)
{
    Bytes b = Copy(d, n);
    Xex_IsEncrypted(b.data(), b.size());
    std::string error;
    Xex_Decrypt(b, KeyBytes(16, 1), error);
    KeyBytes key;
    PlayerKey_Parse(PlayerKey::Wii, Text(d, n), key);
    PlayerKey_Parse(PlayerKey::Xbox360, Text(d, n), key);
}
std::vector<Bytes> XexSeeds()
{
    Bytes x(0x400);
    memcpy(x.data(), "XEX2", 4);
    Be32(x, 0x08, 0x300);
    Be32(x, 0x10, 0x100);
    Be32(x, 0x14, 1);
    Be32(x, 0x18, 0x3FF);
    Be32(x, 0x1C, 0x40);
    Be32(x, 0x40, 0x24);
    Be32(x, 0x44, 0x00010002);
    Be32(x, 0x4C, 0x80);
    return { x, FromText("0x00 11:22-33 44556677 8899aabbccddeeff"), FromText("a = 00112233\n") };
}

// ---- text and JSON from the internet and from mods
void RunGameBanana(const uint8_t* d, size_t n)
{
    const std::string s = Text(d, n);
    std::vector<GbMod> list;
    bool complete = false;
    Gb_ParseList(s, list, complete);
    GbMod mod;
    Gb_ParseDetails(s, mod);
    Gb_HtmlToText(s);
}
std::vector<Bytes> GameBananaSeeds()
{
    return { FromText(R"({"_aMetadata":{"_nRecordCount":1,"_bIsComplete":true,"_nPerpage":15},"_aRecords":[{"_idRow":5,"_sModelName":"Mod","_sName":"A &amp; B","_aSubmitter":{"_sName":"x"},"_aRootCategory":{"_sName":"Skins"},"_nLikeCount":3,"_nViewCount":7,"_tsDateUpdated":1700000000,"_aPreviewMedia":{"_aImages":[{"_sBaseUrl":"https://images.gamebanana.com/a","_sFile":"b.jpg","_sFile220":"c.jpg"}]}}]})"),
             FromText(R"({"_idRow":5,"_sName":"A","_sText":"<p>Hi &#39;you&#x27;<br><li>x</li></p>","_aFiles":[{"_idRow":9,"_sFile":"m.zip","_nFilesize":100,"_sMd5Checksum":"00","_sDownloadUrl":"https://gamebanana.com/dl/9","_sDescription":"d"}],"_nDownloadCount":4,"_sDescription":"s"})"),
             FromText("<b>a</b>&lt;&#1234;&amp;&#x1F600;&nbsp;<script>x</script><a href='y'>z</a>") };
}
void RunGraphicsMod(const uint8_t* d, size_t n)
{
    const fs::path game = GameFolder_Current(), mod = GraphicsMods_UserDir(game) / "GZZE01" / "m";
    static const bool made = [&] {
        WriteHostFile(mod / "a.glsl", "void main() {}");
        WriteHostFile(mod / "a.rastermat", R"({"shader_asset":"s","properties":[]})");
        WriteHostFile(mod / "a.rastershader", R"({"properties":[]})");
        return true;
    }();
    (void)made;
    s_release.gameId = "GZZE01";
    // the first byte: which of the mod's files is the damaged one
    static const char* const files[] = { "metadata.json", "a.rastermat", "a.rastershader" };
    static const Bytes good = FromText(
        R"({"meta":{"title":"t","author":"a"},"groups":[{"name":"g","targets":[{"type":"efb","texture_filename":"efb1_n000001_8x8_4"}]}],"features":[{"group":"g","action":"custom_pipeline","action_data":{"material_asset":"m"}}],"assets":[{"name":"m","data":{"metadata":"a.rastermat"}},{"name":"s","data":{"metadata":"a.rastershader","pixel_shader":"a.glsl"}},{"name":"t","data":{"texture":"a.glsl"}}]})");
    const int which = n ? d[0] % 4 : 0;
    Put(mod / "metadata.json", good);
    if (which == 3) Put(game / "graphic_mods.json", Copy(d + 1, n - 1));
    else if (n) Put(mod / files[which], Copy(d + 1, n - 1));
    GraphicsMods_List("GZZE01", game);
    if (which != 3) GraphicsMods_SetEnabled("GZZE01", game, "user", "GZZE01/m/metadata.json", true);
    GraphicsMods_Load(true);
    GraphicsMods_WantTextureNames();
    const std::string name = "tex1_8x8_0123456789abcdef_4";
    const std::string* names[] = { &name };
    GraphicsMods_TextureLoaded(name);
    GraphicsMods_SkipDraw(names, 1);
    float proj[4][4] = {};
    GraphicsMods_Projection(true, names, 1, proj);
    GraphicsMods_Projection(false, names, 0, proj);
    uint32_t w = 8, h = 8;
    GraphicsMods_BeforeEFB(8, 8, 4, w, h);
    for (const GraphicsModMaterial* m : GraphicsMods_AfterEFB(8, 8, 4))
        for (int chain = 0; m && chain < 100; chain++, m = m->next.get()) Touch(m->values.data(), m->values.size());
    if (which == 1 || which == 2) WriteHostFile(mod / files[which], which == 1 ? R"({"shader_asset":"s","properties":[]})" : R"({"properties":[]})");
}
std::vector<Bytes> GraphicsModSeeds()
{
    auto with = [](char which, const char* s) { return FromText(std::string(1, which) + s); };
    return {
        with(0, R"({"meta":{"title":"t","author":"a","description":"d"},"groups":[{"name":"g","targets":[{"type":"efb","texture_filename":"efb1_n000001_8x8_4"},{"type":"draw_started","pretty_name":"x","texture_filename":"tex1_8x8_0123456789abcdef_4"},{"type":"projection","value":"2d","texture_filename":"tex1_8x8_0123456789abcdef_4"},{"type":"load_texture","texture_filename":"tex1_8x8_0123456789abcdef_4"}]}],"features":[{"group":"g","action":"skip"},{"group":"g","action":"scale","action_data":{"X":2,"Y":1.5,"Z":1}},{"group":"g","action":"move","action_data":{"X":1,"Y":1,"Z":1}},{"group":"g","action":"print"}]})"),
        with(0, R"({"meta":{"title":"t"},"groups":[{"name":"g","targets":[{"type":"efb","texture_filename":"efb1_8x8_4"}]}],"features":[{"group":"g","action":"custom_pipeline","action_data":{"material_asset":"m"}}],"assets":[{"name":"m","data":{"metadata":"a.rastermat"}},{"name":"s","data":{"metadata":"a.rastershader","pixel_shader":"a.glsl"}},{"name":"t","data":{"texture":"a.glsl"}}]})"),
        with(1, R"({"shader_asset":"s","next_material_asset":"m","properties":[{"code_name":"a","type":"float","value":1.5},{"code_name":"b","type":"rgba","value":[1,2,3,4]},{"code_name":"c","type":"bool","value":true}],"textures":[{"asset":"t"}]})"),
        with(2, R"({"properties":[{"code_name":"a","type":"float","default":1,"description":""},{"code_name":"b","type":"rgba","default":[1,2,3,4]},{"code_name":"c","type":"bool","default":true}],"samplers":[{"name":"x","type":1}]})"),
        with(3, R"({"mods":[{"source":"user","path":"GZZE01/m/metadata.json","enabled":true,"weight":1}]})"),
    };
}
void RunModFolder(const uint8_t* d, size_t n)
{
    const fs::path root = s_root / "modroot", mod = root / "m";
    static const bool made = [&] {
        for (const char* f : { "hooks/a.cpp", "patches/main.dol.ips", "files/a.bin" }) WriteHostFile(mod / f, "x");
        return true;
    }();
    (void)made;
    Put(mod / (n && (d[0] & 1) ? "mod.ini" : "mod.json"), Copy(d + !!n, n ? n - 1 : 0));
    Mods_Scan({ root }, {}, "GZZE01");
    CodeMods_Scan(mod);
}
std::vector<Bytes> ModFolderSeeds()
{
    return { FromText(" {\"code\":{\"hooks\":[\"hooks/a.cpp\"],\"patches\":[\"patches/main.dol.ips\"]},\"name\":\"m\"}"),
             FromText("\1name = A mod\nauthor = B\nversion = 1.0\ngames = GZZE01, GZZP01\ndescription = x\n") };
}
void RunVdf(const uint8_t* d, size_t n)
{
    std::vector<steam::Node> top;
    std::string why;
    if (!steam::ParseVdf(Copy(d, n), top, why)) return;
    steam::Shortcut s;
    s.name = "a";
    s.exe = "/b";
    bool updated = false;
    steam::AddShortcut(top, s, updated);
    steam::WriteVdf(top);
}
std::vector<Bytes> VdfSeeds()
{
    std::vector<steam::Node> top;
    std::string why;
    steam::ParseVdf(FromText(std::string("\0shortcuts\0\x08\x08", 13)), top, why);
    steam::Shortcut s;
    s.name = "a";
    s.exe = "/b";
    bool updated = false;
    steam::AddShortcut(top, s, updated);
    return { steam::WriteVdf(top), FromText(std::string("\0shortcuts\0\x08\x08", 13)) };
}

// ---- Gecko codes: as text, as a .gct and inside a main.dol, then run on made-up memory
void RunGecko(const uint8_t* d, size_t n)
{
    if (!n) return;
    const Bytes b = Copy(d + 1, n - 1);
    if (d[0] % 3 == 2)
    {
        Gecko_ListInDol(b);
        return;
    }
    static Bytes memory(1 << 20);
    std::fill(memory.begin(), memory.end(), (uint8_t)0);
    auto at = [](uint32_t a) { return &memory[a & 0xFFFFF]; };   // (byte by byte: it goes round at the end)
    GeckoMemory m;
    m.read8 = [&](uint32_t a) { return *at(a); };
    m.read16 = [&](uint32_t a) { return (uint16_t)(*at(a) << 8 | *at(a + 1)); };
    m.read32 = [&](uint32_t a) { return (uint32_t)*at(a) << 24 | (uint32_t)*at(a + 1) << 16 | (uint32_t)*at(a + 2) << 8 | *at(a + 3); };
    m.write8 = [&](uint32_t a, uint8_t v) { *at(a) = v; };
    m.write16 = [&](uint32_t a, uint16_t v) { *at(a) = (uint8_t)(v >> 8); *at(a + 1) = (uint8_t)v; };
    m.write32 = [&](uint32_t a, uint32_t v) { for (int i = 0; i < 4; i++) *at(a + i) = (uint8_t)(v >> (24 - 8 * i)); };
    m.isCode = [](uint32_t a) { return (a & 0xFFFFFF) < 0x10000; };
    m.hookOn = [](uint32_t) {};
    GeckoEngine engine(std::move(m));
    engine.SetCodes(d[0] % 3 ? Gecko_ParseGct(b, "x") : Gecko_ParseText(Text(b.data(), b.size())));
    for (int i = 0; i < 3; i++) engine.RunFrame();
}
std::vector<Bytes> GeckoSeeds()
{
    const std::string lines =
        "$A\n04012340 11223344\n06012350 00000006\n01020304 05060000\n08012360 00000001\n20050004 00000001\n"
        "$B\n28012340 00001122\n4A000000 80010000\n14000010 00000005\nE0000000 80008000\n"
        "$C\n60000003 00000000\n86000001 00000004\n80000001 00000001\n62000000 00000000\n"
        "$D\nC2020000 00000002\n60000000 60000000\n60000000 00000000\n"
        "$E\n8A000001 00000010\n8C000005 80010000\nCC000000 00000000\n42000000 81000000\n4E000000 00000000\nF6000001 80008010\n11223344 55667788\nD2000000 00000001\n60000000 00000000\n";
    std::string hex;
    for (size_t i = 0; i < lines.size();)
    {
        const size_t end = lines.find('\n', i);
        if (lines[i] != '$') for (size_t k = i; k < end; k++) if (lines[k] != ' ') hex += lines[k];
        i = end + 1;
    }
    Bytes gct = { 1, 0x00, 0xD0, 0xC0, 0xDE, 0x00, 0xD0, 0xC0, 0xDE };
    for (size_t i = 0; i + 1 < hex.size(); i += 2) gct.push_back((uint8_t)strtoul(hex.substr(i, 2).c_str(), nullptr, 16));
    for (int i = 0; i < 8; i++) gct.push_back(i ? 0 : 0xF0);
    Bytes dol(0x100 + 0x40);
    Be32(dol, 0x00, 0x100);
    Be32(dol, 0x48, 0x80001800);
    Be32(dol, 0x90, 0x40);
    Be32(dol, 0x100, 0x00D0C0DE);
    Be32(dol, 0x104, 0x00D0C0DE);
    dol.insert(dol.begin(), 2);
    return { FromText(std::string(1, '\0') + lines), gct, dol };
}

// ---- pictures: .dds files of texture packs, and textures as they lie in a disc's files
void RunDds(const uint8_t* d, size_t n)
{
    // (behind a "DDS " of its own: without it nothing else is read)
    const std::string s = "DDS " + Text(d, n);
    std::string why;
    Gfx_Release(HiRes_TextureFromBytes(s));
    Gfx_Release(HiRes_LayeredFromBytes(s, true, why));
    Gfx_Release(HiRes_LayeredFromBytes(s, false, why));
}
std::vector<Bytes> DdsSeeds()
{
    std::vector<Bytes> out;
    auto make = [&](const char* fourcc, uint32_t dxgi, uint32_t layers, size_t data) {
        Bytes b(124 + (dxgi ? 20 : 0) + data);
        Le32(b, 0, 124);
        Le32(b, 4, 0x000A1007);
        Le32(b, 8, 16);
        Le32(b, 12, 16);
        Le32(b, 24, 3);          // levels
        Le32(b, 72, 32);
        Le32(b, 76, fourcc ? 4 : 0x41);
        if (fourcc) memcpy(&b[80], fourcc, 4);
        else
        {
            Le32(b, 84, 32);
            Le32(b, 88, 0x00FF0000);
            Le32(b, 92, 0x0000FF00);
            Le32(b, 96, 0x000000FF);
            Le32(b, 100, 0xFF000000);
        }
        Le32(b, 104, 0x00401008);
        if (layers == 6) Le32(b, 108, 0xFE00);
        if (dxgi)
        {
            Le32(b, 124, dxgi);
            Le32(b, 128, 3);
            Le32(b, 132, layers == 6 ? 4 : 0);
            Le32(b, 136, layers == 6 ? 1 : layers);
        }
        out.push_back(b);
    };
    make("DXT1", 0, 1, 168);
    make("DXT5", 0, 1, 336);
    make(nullptr, 0, 1, 1344);
    make("DX10", 98, 1, 336);
    make("DX10", 98, 6, 2016);
    make("DX10", 28, 2, 2688);
    return out;
}
void RunTexture(const uint8_t* d, size_t n)
{
    if (n < 6) return;
    const uint32_t fmt = d[0] & 15, w = d[1] % 130 + 1, h = d[2] % 130 + 1, tlutFmt = d[3] & 3, copy = d[4] & 15;
    // buffers of exactly the sizes the header promises, so one byte too far shows
    const size_t size = GXTex_Size(fmt, w, h), palette = fmt == TF_C4 ? 32 : fmt == TF_C8 ? 512 : fmt == TF_C14X2 ? 32768 : 0;
    std::unique_ptr<uint8_t[]> src(new uint8_t[size]()), pal(palette ? new uint8_t[palette]() : nullptr);
    std::unique_ptr<uint32_t[]> out(new uint32_t[(size_t)w * h]);
    for (size_t i = 0; i < size; i++) src[i] = d[5 + i % (n - 5)];
    for (size_t i = 0; i < palette; i++) pal[i] = d[5 + i % (n - 5)];
    GXTex_Decode(out.get(), src.get(), w, h, fmt, pal.get(), tlutFmt);
    if (d[5] & 1) GXTex_Decode(out.get(), src.get(), w, h, fmt, nullptr, tlutFmt);
    const size_t room = (size_t)d[3] * 64;
    std::unique_ptr<uint8_t[]> dst(new uint8_t[room]);
    GXTex_EncodeCopy(dst.get(), (uint32_t)room, d[4] / 16 * 32, (const uint8_t*)out.get(), w * 4, w, h, copy);
}
std::vector<Bytes> TextureSeeds()
{
    std::vector<Bytes> out;
    for (uint8_t f = 0; f < 16; f++) out.push_back({ f, 31, 31, (uint8_t)(f * 16 + f % 3), (uint8_t)(f + 0x40), 1, 2, 3, 0xFF });
    return out;
}

// ---- FIFO recordings
void RunFifo(const uint8_t* d, size_t n)
{
    const fs::path file = s_root / "r.rafifo";
    Put(file, Copy(d, n));
    std::vector<FifoFileRecord> records;
    FILE* f = fopen(file.string().c_str(), "rb");
    if (!f) return;
    FifoFile_ReadRecords(f, records);
    fclose(f);
    Bytes data;
    size_t left = 64 << 20;   // (the whole input, not each record, within reason)
    for (const FifoFileRecord& r : records)
        if (r.size <= left && FifoFile_Unpack(r, data)) left -= r.size;
}
std::vector<Bytes> FifoSeeds()
{
    Bytes b;
    for (char type : { 'M', 'C', 'F' })
    {
        const std::string raw(type == 'F' ? 0 : 5000, type);
        std::string packed(compressBound((uLong)raw.size()), '\0');
        uLongf n = (uLongf)packed.size();
        compress2((Bytef*)packed.data(), &n, (const Bytef*)raw.data(), (uLong)raw.size(), 1);
        if (type == 'F') n = 0;
        const size_t at = b.size() + 1;
        b.push_back((uint8_t)type);
        b.resize(at + 8);
        Le32(b, at, (uint32_t)raw.size());
        Le32(b, at + 4, (uint32_t)n);
        b.insert(b.end(), packed.begin(), packed.begin() + (ptrdiff_t)n);
    }
    return { b };
}

// ---- an installed game's file table (sys/fst.bin; the first byte: GameCube or Wii)
void RunDisc(const uint8_t* d, size_t n)
{
    if (!n) return;
    const fs::path data = s_root / "disc";
    Bytes boot(0x440);
    memcpy(boot.data(), "GZZE01", 6);
    Be32(boot, d[0] & 1 ? 0x18 : 0x1C, d[0] & 1 ? 0x5D1C9EA3 : 0xC2339F3D);
    Be32(boot, 0x420, 0x3000);
    Be32(boot, 0x424, 0x4000);
    Put(data / "sys" / "boot.bin", boot);
    Put(data / "sys" / "fst.bin", Copy(d + 1, n - 1));
    static const bool made = [&] { WriteHostFile(data / "files" / "a.bin", "hello"); return true; }();
    (void)made;
    if (!Disc_Open(data.string(), "", {})) return;
    Bytes buffer(0x3000);
    for (uint64_t at : { 0ull, 0x2FF0ull, 0x3F00ull, 0x5000ull, 0xFFFFFFF0ull, 0x3FFFFFFF0ull }) Disc_ReadPartition(at, 0x3000, buffer.data());
    std::string text;
    for (const char* name : { "a.bin", "/dir/b.bin", "A.BIN" }) Disc_ReadFileByPath(name, text);
}
std::vector<Bytes> DiscSeeds()
{
    std::vector<Bytes> out;
    for (uint8_t wii : { 0, 1 })
    {
        const std::string names("\0a.bin\0dir\0b.bin\0\x82\x93.bin\0", 24);
        Bytes f(1 + 5 * 12);
        f[0] = wii;
        auto entry = [&](int i, uint32_t name, uint32_t a, uint32_t b) { Be32(f, 1 + i * 12, name); Be32(f, 5 + i * 12, a); Be32(f, 9 + i * 12, b); };
        entry(0, 0x01000000, 0, 5);
        entry(1, 1, 0x5000 >> (wii * 2), 5);
        entry(2, 0x01000007, 0, 4);
        entry(3, 11, 0x6000 >> (wii * 2), 7);
        entry(4, 17, 0x7000 >> (wii * 2), 7);
        f.insert(f.end(), names.begin(), names.end());
        out.push_back(f);
    }
    return out;
}

// ---- config.ini
void RunConfig(const uint8_t* d, size_t n)
{
    const fs::path file = s_root / "config.ini", game = s_root / "game.ini";
    Put(file, Copy(d, n));
    Put(game, Copy(d, n / 2));
    g_config = Config{};
    Config_Load(file.string());
    Config_Save();
    Config_UseLayered(file.string(), game.string());
    Config_Save();
    Config_Switch(file.string());
}
std::vector<Bytes> ConfigSeeds()
{
    const fs::path file = s_root / "seed.ini";
    g_config = Config{};
    Config_Load(file.string());   // (writes one with every setting)
    // (the second: paths in the encoding of a Western European Windows, as an old editor saves them)
    return { FromText(ReadHostFile(file)), FromText("[Paths]\ndata = C:/Spiele/Pok\xE9mon\niso = Pok\xE9mon.iso\nmods = \x82\x93\n") };
}

const FuzzTarget* Targets(size_t& count)
{
    static const FuzzTarget t[] = {
        { "patch", RunPatch, PatchSeeds },
        { "card", RunCard, CardSeeds },
        { "save", RunSave, SaveSeeds },
        { "banner", RunBanner, BannerSeeds },
        { "xbox", RunXbox, XboxSeeds },
        { "xex", RunXex, XexSeeds },
        kArchiveTarget,
        { "gamebanana", RunGameBanana, GameBananaSeeds },
        { "gfxmod", RunGraphicsMod, GraphicsModSeeds },
        { "modfolder", RunModFolder, ModFolderSeeds },
        { "vdf", RunVdf, VdfSeeds },
        { "gecko", RunGecko, GeckoSeeds },
        { "dds", RunDds, DdsSeeds },
        { "texture", RunTexture, TextureSeeds },
        { "fifo", RunFifo, FifoSeeds },
        { "disc", RunDisc, DiscSeeds },
        kImageTarget,
        { "config", RunConfig, ConfigSeeds },
    };
    count = std::size(t);
    return t;
}
const FuzzTarget* Find(const char* name)
{
    size_t n = 0;
    const FuzzTarget* t = Targets(n);
    for (size_t i = 0; i < n; i++)
        if (name && !strcmp(t[i].name, name)) return &t[i];
    printf("no target \"%s\"; there are:", name ? name : "");
    for (size_t i = 0; i < n; i++) printf(" %s", t[i].name);
    printf("\n");
    exit(2);
}
void Start()
{
    // (RECOMP_FUZZ_DIR: where the folder for files goes, e.g. one in memory)
    const char* dir = getenv("RECOMP_FUZZ_DIR");
    s_root = (dir ? fs::path(dir) : fs::temp_directory_path()) / ("recomparch_fuzz_" + std::to_string(RECOMP_FUZZ_PID()));
    fs::create_directories(s_root);
    // the folder goes at the end, also when libFuzzer ends the process
    atexit([] { std::error_code ec; fs::remove_all(s_root, ec); });
}
void One(const FuzzTarget& t, const uint8_t* d, size_t n)
{
    // (an exact copy on the heap: a read past the input's end shows)
    std::unique_ptr<uint8_t[]> copy(new uint8_t[n]);
    if (n) memcpy(copy.get(), d, n);
    t.run(copy.get(), n);
}
}   // namespace

#ifdef RECOMP_LIBFUZZER
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    static const FuzzTarget* t = [] {
        Start();
        return Find(getenv("RECOMP_FUZZ_TARGET"));
    }();
    One(*t, data, size);
    return 0;
}
#else
// One change of a kind that finds things: a flipped bit, a byte, a 16 or 32 bit number at one of the
// edges, a piece cut out, doubled or taken from another input
static void Change(Bytes& b, const std::vector<Bytes>& pool, std::mt19937& rng)
{
    auto below = [&](size_t n) { return n ? (size_t)(rng() % n) : 0; };
    static const uint32_t edges[] = { 0, 1, 2, 4, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000,
                                      0xFFFFFFF0, 0xFFFFFFF8, 0xFFFFFFFC, 0xFFFFFFFF };
    if (b.empty()) b.push_back((uint8_t)rng());
    // (a header is where the numbers are: half of the changes are in the first 512 bytes)
    const size_t at = below(rng() & 1 ? std::min<size_t>(b.size(), 512) : b.size());
    switch (rng() % 9)
    {
    case 0: b[at] ^= (uint8_t)(1u << (rng() & 7)); break;
    case 1: b[at] = (uint8_t)rng(); break;
    case 2: b[at] = (uint8_t)(b[at] + (rng() % 9) - 4); break;
    case 3:
    case 4:
    {
        const uint32_t v = edges[below(std::size(edges))] + (rng() % 3 ? 0 : (uint32_t)(rng() % 64) - 32);
        const size_t n = rng() & 1 ? 4 : 2;
        const bool big = rng() & 1;
        for (size_t i = 0; i < n && at + i < b.size(); i++) b[at + i] = (uint8_t)(v >> (8 * (big ? n - 1 - i : i)));
        break;
    }
    case 5: b.erase(b.begin() + (ptrdiff_t)at, b.begin() + (ptrdiff_t)(at + below(std::min<size_t>(b.size() - at, 64)))); break;
    case 6: b.resize(at); break;
    case 7:
    {
        const Bytes piece(b.begin() + (ptrdiff_t)at, b.begin() + (ptrdiff_t)(at + below(std::min<size_t>(b.size() - at, 256))));
        b.insert(b.begin() + (ptrdiff_t)below(b.size()), piece.begin(), piece.end());
        break;
    }
    default:
    {
        const Bytes& other = pool[below(pool.size())];
        const size_t from = below(other.size()), n = below(std::min<size_t>(other.size() - from, 256));
        for (size_t i = 0; i < n && at + i < b.size(); i++) b[at + i] = other[from + i];
    }
    }
}

int main(int argc, char** argv)
{
    double seconds = 20;
    uint32_t seed = 1;
    size_t inputs = 0;   // (0: as many as the time allows)
    std::vector<const FuzzTarget*> run;
    Start();
    for (int i = 1; i < argc; i++)
    {
        const std::string a = argv[i];
        if (a == "--seconds" && i + 1 < argc) seconds = atof(argv[++i]);
        else if (a == "--seed" && i + 1 < argc) seed = (uint32_t)strtoul(argv[++i], nullptr, 10);
        else if (a == "--inputs" && i + 1 < argc) inputs = (size_t)strtoull(argv[++i], nullptr, 10);
        else if (a == "--file" && i + 2 < argc)
        {
            const FuzzTarget* t = Find(argv[++i]);
            while (++i < argc)
            {
                const std::string s = ReadHostFile(argv[i]);
                One(*t, (const uint8_t*)s.data(), s.size());
                printf("%s: came back\n", argv[i]);
            }
            return 0;
        }
        else if (a == "--seeds" && i + 1 < argc)
        {
            size_t n = 0;
            const FuzzTarget* t = Targets(n);
            for (size_t k = 0; k < n; k++)
            {
                int number = 0;
                for (const Bytes& b : t[k].seeds()) Put(fs::path(argv[i + 1]) / t[k].name / std::to_string(number++), b);
            }
            return 0;
        }
        else run.push_back(Find(argv[i]));
    }
    if (run.empty())
    {
        size_t n = 0;
        const FuzzTarget* t = Targets(n);
        for (size_t i = 0; i < n; i++) run.push_back(&t[i]);
    }
    printf("seed %u\n", seed);
    fflush(stdout);
    for (const FuzzTarget* t : run)
    {
        std::mt19937 rng(seed);
        const std::vector<Bytes> seeds = t->seeds();
        const auto start = std::chrono::steady_clock::now();
        auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
        size_t runs = 0;
        double slowest = 0;
        // (the good files first, unchanged; they count as inputs too)
        while (runs < seeds.size() || (inputs ? runs < inputs : elapsed() < seconds / (double)run.size()))
        {
            Bytes b = runs < seeds.size() ? seeds[runs] : seeds[rng() % seeds.size()];
            if (runs >= seeds.size())
                for (uint32_t k = rng() % 6 + 1; k; k--) Change(b, seeds, rng);
            runs++;
            const double before = elapsed();
            try
            {
                One(*t, b.data(), b.size());
            }
            catch (const std::exception& e)
            {
                const fs::path keep = fs::current_path() / (std::string("fuzz_fail_") + t->name);
                Put(keep, b);
                printf("%s: an exception came out of the reader (%s); the input: %s\n", t->name, e.what(), PathShown(keep).c_str());
                printf("again: recomparch_fuzz --seed %u --inputs %zu %s\n", seed, runs, t->name);
                return 1;
            }
            slowest = std::max(slowest, elapsed() - before);
        }
        printf("%-10s %8zu inputs, slowest %.0f ms\n", t->name, runs, slowest * 1000);
        fflush(stdout);
        if (slowest > 10)
        {
            printf("%s: an input took %.1f s\n", t->name, slowest);
            return 1;
        }
    }
    return 0;
}
#endif
