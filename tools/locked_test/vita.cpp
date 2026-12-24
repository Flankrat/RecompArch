// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_locked_test, the Vita: a package and a game's folder, with a licence. All made up.
#include "locked_test.h"
#include "vita/vita_package.h"
#include "../vita_key_test/make_vita.h"

using namespace locked_test;

// A zip with these files as they are, with the right checksums
// (size: what it says it has unpacked, for data that is packed; like: its bytes are the ones of this file before it)
struct InZip { std::string name; VitaBytes data; uint32_t size = 0; int like = -1; };
static uint32_t Crc(const uint8_t* p, size_t n)
{
    static const auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; i++)
        {
            t[i] = i;
            for (int k = 0; k < 8; k++) t[i] = t[i] & 1 ? 0xEDB88320u ^ t[i] >> 1 : t[i] >> 1;
        }
        return t;
    }();
    uint32_t crc = ~0u;
    while (n--) crc = table[(crc ^ *p++) & 0xFF] ^ crc >> 8;
    return ~crc;
}
static VitaBytes Zip(const std::vector<InZip>& files)
{
    VitaBytes out, list;
    std::vector<uint32_t> places;
    const auto put = [](VitaBytes& b, uint32_t v, int n) { for (int i = 0; i < n; i++) b.push_back((uint8_t)(i < 4 ? v >> 8 * i : 0)); };
    for (const InZip& file : files)
    {
        const InZip f{ file.name, file.like < 0 ? file.data : files[file.like].data, file.size };
        const uint32_t crc = Crc(f.data.data(), f.data.size());
        const uint32_t at = file.like < 0 ? (uint32_t)out.size() : places[file.like], size = (uint32_t)f.data.size();
        places.push_back(at);
        const auto facts = [&](VitaBytes& b) {
            put(b, 20, 2), put(b, 0, 2), put(b, f.size ? 8 : 0, 2), put(b, 0, 4), put(b, crc, 4), put(b, size, 4), put(b, f.size ? f.size : size, 4), put(b, (uint32_t)f.name.size(), 2), put(b, 0, 2);
        };
        if (file.like < 0)
        {
            put(out, 0x04034B50, 4), facts(out);
            out.insert(out.end(), f.name.begin(), f.name.end()), out.insert(out.end(), f.data.begin(), f.data.end());
        }
        put(list, 0x02014B50, 4), put(list, 20, 2), facts(list), put(list, 0, 10), put(list, at, 4);
        list.insert(list.end(), f.name.begin(), f.name.end());
    }
    const uint32_t at = (uint32_t)out.size();
    out.insert(out.end(), list.begin(), list.end());
    put(out, 0x06054B50, 4), put(out, 0, 4), put(out, (uint32_t)files.size(), 2), put(out, (uint32_t)files.size(), 2), put(out, (uint32_t)list.size(), 4), put(out, at, 4), put(out, 0, 2);
    return out;
}
// A file in the installed package
static VitaBytes FromPackage(const Installed& i, const std::string& name, size_t most = 64u << 20)
{
    const VitaBytes zip = Read(Rom_MainFile(i.to));
    VitaBytes out;
    vita::FromZip({ zip.data(), zip.size() }, name, most, out);
    return out;
}
static bool FinePackage(const Installed& i)
{
    const VitaBytes zip = Read(Rom_MainFile(i.to));
    // every file in it is where both lists say, unpacked, with the right size and checksum
    const vita::Bytes z{ zip.data(), zip.size() };
    size_t row = zip.size() < 22 ? 0 : z.At(zip.size() - 6, 4);
    for (uint32_t n = zip.size() < 22 ? 0 : z.At(zip.size() - 12, 2); n--;)
    {
        const size_t local = z.At(row + 42, 4), size = z.At(row + 24, 4), length = z.At(row + 28, 2);
        if (z.At(row, 4) != 0x02014B50 || z.At(local, 4) != 0x04034B50 || z.At(row + 10, 2) || z.At(local + 14, 4) != z.At(row + 16, 4) || z.At(local + 22, 4) != size) return false;
        const vita::Bytes data = z.From(local + 30 + z.At(local + 26, 2), size);
        if (size && (!data.data || Crc(data.data, size) != z.At(row + 16, 4))) return printf("  a wrong checksum in the package\n"), false;
        row += 46 + length;
    }
    return Good(i, zip) && vita::LookAtPackage({ zip.data(), zip.size() }) == vita::PackageKind::Fine;
}

void locked_test::Vita()
{
    const fs::path root = Root() / "vita";
    const VitaBytes data(5000, 0x77);
    // ---- every build: a folder with a readable program
    {
        const VitaBytes readable = MakeSelf(1, 0x03600000000ull, nullptr, false).plain;
        CHECK(!LockedGame_Is(Write(root / "bare" / "eboot.bin", readable)));   // (no sce_sys beside it: it could be anything)
        Write(root / "Homebrew" / "sce_sys" / "param.sfo", Sfo("Own Home"));
        Write(root / "Homebrew" / "data" / "a.bin", data);
        const fs::path boot = Write(root / "Homebrew" / "eboot.bin", readable);
        CHECK(LockedGame_Is(boot) && Install_GameTitle(boot) == "Own Home");
        const Installed i = Install(boot);
        CHECK(FinePackage(i) && FromPackage(i, "data/a.bin") == data && FromPackage(i, "eboot.bin") == readable);
        // the player's licence where the console keeps it, in the game's own folder: no part of the game, and not in the install
        const VitaBytes own = Licence(kId), key(own.begin() + 0x50, own.begin() + 0x60), text(512, 'a');
        const std::string before = Install_GameId(boot);
        Write(root / "Homebrew" / "sce_sys" / "package" / "work.bin", own);
        CHECK(Install_GameId(boot) == before);
        const Installed kept = Install(boot);
        CHECK(FinePackage(kept) && FromPackage(kept, "sce_sys/package/work.bin").empty() && !Holds(kept.to, key));
        Write(root / "Homebrew" / "data" / "b.txt", text);   // (a game's own file of the same size, all letters)
        CHECK(FromPackage(Install(boot), "data/b.txt") == text);
        // a readable package is the row's own: one file, unchanged
        const fs::path package = Write(root / "Own.vpk", Zip({ { "eboot.bin", readable } }));
        CHECK(!LockedGame_Is(package) && Rom_IsFile(package) && Good(Install(package), Read(package)));
    }
#if RECOMP_PLAYER_KEYS
    const NamedKeys keys = AllValues();
    const VitaBytes licence = Licence(kId), secret(licence.begin() + 0x50, licence.begin() + 0x60);
    VitaBytes plain;
    const VitaBytes locked = Encrypted(3, 0x03600000000ull, keys, licence, &plain);
    const std::vector<InZip> files = { { "sce_sys/param.sfo", Sfo("Own Garden") }, { "eboot.bin", locked }, { "sce_module/own.suprx", locked }, { "data/a.bin", data } };
    const fs::path package = Write(root / "package" / "Own Garden (World).vpk", Zip(files));
    CHECK(LockedGame_Is(package) && Install_GameId(package).size() == 12 && Install_GameTitle(package) == "Own Garden");
    CHECK(WantsKey(Install(package), PlayerKey::Vita));
    CHECK(SaveKeys(PlayerKey::Vita, keys));
    CHECK(Failed(Install(package), "Vita game (Own Garden) needs its licence file", InstallNeeds::Licence));
    InstallAnswers answer;
    answer.licence = Write(root / "licences" / "a.rif", Licence(kOtherId));
    CHECK(Failed(Install(package, answer), "This copy can't be opened here."));
    answer.licence = Write(root / "licences" / "b.rif", Licence(kId, 9));   // (this game's, but another console's)
    CHECK(Failed(Install(package, answer), "This copy can't be opened here."));
    answer.licence = Write(root / "licences" / "c.rif", licence);
    const auto check = [&](const Installed& i) {
        return FinePackage(i) && FromPackage(i, "eboot.bin") == plain && FromPackage(i, "sce_module/own.suprx") == plain && FromPackage(i, "data/a.bin") == data && !Holds(i.to, secret);
    };
    {
        Watch watch({ secret, keys.at("vita_app_key_3"), Hex(keys.at("vita_app_key_3"), true) });
        watch.Start();
        const Installed i = Install(package, answer);
        CHECK(watch.Left() == 0 && check(i));
    }
    // the licence in the package itself, as it is and packed: left out
    {
        std::vector<InZip> with = files;
        VitaBytes packed = { 1, 0, 2, 0xFF, 0xFD };   // (one stored block of 512 bytes)
        packed.insert(packed.end(), licence.begin(), licence.end());
        with.push_back({ "sce_sys/package/work.bin", licence }), with.push_back({ "sce_sys/package/again.bin", packed, 512 });
        const Installed i = Install(Write(root / "with" / "Own Garden.vpk", Zip(with)), answer);
        CHECK(check(i) && FromPackage(i, "sce_sys/package/work.bin").empty() && FromPackage(i, "sce_sys/package/again.bin").empty());
    }
    Write(root / "package" / "own.rif", licence);   // beside the package: nothing is asked
    CHECK(check(Install(package)));
    CHECK(Install(package, {}, true).result == InstallResult::Canceled);
    // ---- the same as a folder, with the licence where the console keeps it
    const fs::path game = root / "ux0" / "app" / "TEST00001";
    for (const InZip& f : files) Write(game / f.name, f.data);
    CHECK(Failed(Install(game / "eboot.bin"), "(Own Garden) needs its licence file", InstallNeeds::Licence));
    Write(root / "ux0" / "license" / "app" / "TEST00001" / "x.rif", licence);
    CHECK(check(Install(game / "eboot.bin")));
    // ---- values that aren't there, or are wrong; a damaged program; packages with bytes changed
    NamedKeys less = keys;
    less.erase("vita_app_iv_3");
    CHECK(SaveKeys(PlayerKey::Vita, less) && Failed(Install(package), "vita_app_iv_3"));
    less = keys, less["vita_app_key_3"][0] ^= 1;
    CHECK(SaveKeys(PlayerKey::Vita, less) && Failed(Install(package), "This copy can't be opened here.") && SaveKeys(PlayerKey::Vita, keys));
    std::vector<InZip> hurt = files;
    hurt[2].data.resize(hurt[2].data.size() - 10);
    CHECK(Failed(Install(Write(root / "package" / "hurt.vpk", Zip(hurt))), "Damaged or incomplete: sce_module/own.suprx."));
    // files that share their bytes: together more than the package has. And a program that says it is larger than any
    std::vector<InZip> same = files;
    same[3].data.resize(200000, 1);
    for (int n = 0; n < 3; n++) same.push_back({ "data/" + std::to_string(n) + ".bin", {}, 0, 3 });
    CHECK(Failed(Install(Write(root / "package" / "same.vpk", Zip(same))), "Damaged or incomplete: the game's package."));
    std::vector<InZip> large = files;
    large.push_back({ "sce_module/large.suprx", { 1, 8, 0, 0xF7, 0xFF, 'S', 'C', 'E', 0, 3, 0, 0, 0 }, (512u << 20) + 1 });
    CHECK(Failed(Install(Write(root / "package" / "large.vpk", Zip(large))), "a file of this game has 513 MB (sce_module/large.suprx)"));
    VitaBytes bit = Zip(files);
    const auto at = std::search(bit.begin(), bit.end(), locked.end() - 40, locked.end());
    CHECK(at != bit.end());
    *at ^= 1;   // (in eboot.bin, where only the package's checksum can tell)
    CHECK(Failed(Install(Write(root / "package" / "bit.vpk", bit)), "Damaged or incomplete: eboot.bin."));
    uint32_t seed = 7;
    for (int n = 0; n < 200; n++)
    {
        VitaBytes bad = Zip(files);
        for (int k = 0; k < 2; k++) seed = seed * 1103515245u + 12345u, bad[bad.size() - 1 - (seed >> 8) % 300] ^= (uint8_t)(1 + (seed >> 24) % 255);
        const Installed i = Install(Write(root / "package" / ("bad" + std::to_string(n) + ".vpk"), bad));
        CHECK(i.result == InstallResult::Ok || i.result == InstallResult::OpenFailed);
    }
    // ---- large games: over 64 MB, with the programs behind the data, as a package and as a folder
    {
        VitaBytes much(70u << 20);
        for (size_t i = 0; i < much.size(); i += 512) much[i] = (uint8_t)(i >> 9), much[i + 1] = (uint8_t)(i >> 17);
        std::vector<InZip> large = { { "data/much.bin", much } };
        large.insert(large.end(), files.begin(), files.end());
        const fs::path big = Write(root / "package" / "Own Large.vpk", Zip(large));
        CHECK(LockedGame_Is(big));
        Installed i = Install(big);
        CHECK(check(i) && FromPackage(i, "data/much.bin", 80u << 20) == much);
        Write(game / "data" / "much.bin", much);
        i = Install(game / "eboot.bin");
        CHECK(check(i) && FromPackage(i, "data/much.bin", 80u << 20) == much);
        CHECK(Install(big, {}, true).result == InstallResult::Canceled);
        std::error_code ec;
        fs::remove(game / "data" / "much.bin", ec);
        // (cut off inside the data: the list at its end is gone)
        fs::resize_file(big, 60u << 20, ec);
        CHECK(!ec && !LockedGame_Is(big));
        // files and games over what the build step and a zip can take: said before anything is asked or written
        std::ofstream(game / "data" / "large.bin", std::ios::binary).put('x');
        fs::resize_file(game / "data" / "large.bin", (512ull << 20) + 1, ec);
        CHECK(!ec && Failed(Install(game / "eboot.bin"), "a file of this game has 513 MB (data/large.bin)"));
        fs::resize_file(game / "data" / "large.bin", 4ull << 30, ec);
        CHECK(!ec && Failed(Install(game / "eboot.bin"), "over 4095 MB"));
        fs::remove(game / "data" / "large.bin", ec);
    }
    NoKeys();
#else
    const VitaBytes marked = MakeSelf(1, 0x03600000000ull, kId).plain;   // (says that it is encrypted)
    Write(root / "Locked" / "sce_sys" / "param.sfo", Sfo("X"));
    CHECK(!LockedGame_Is(Write(root / "Locked" / "eboot.bin", marked)));
    const fs::path package = Write(root / "Locked.vpk", Zip({ { "eboot.bin", marked } }));
    CHECK(!LockedGame_Is(package) && Install_OpenError(package).find("encrypted PlayStation Vita game") != std::string::npos);
#endif
}
