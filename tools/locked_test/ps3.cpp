// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_locked_test, the PlayStation 3: a game's folder, a download with a licence, and a disc's image. All made up.
#include "locked_test.h"
#include "../ps3_key_test/make_ps3.h"
#include "install/ps3_package.h"
#include "platform/sha1.h"

using namespace locked_test;

// A disc image with these files: ISO 9660 with short names, and with the long ones besides (wide). big: this file is listed in two pieces
struct OnDisc { std::string path; Bytes data; };
static Bytes MakeDisc(const std::vector<OnDisc>& files, bool wide, const std::string& big = "")
{
    struct Node { std::map<std::string, Node> in; const Bytes* data = nullptr; uint32_t sector[2] = {}, at = 0; };
    Node root;
    for (const OnDisc& f : files)
    {
        Node* n = &root;
        size_t from = 0;
        for (size_t to; (to = f.path.find('/', from)) != std::string::npos; from = to + 1) n = &n->in[f.path.substr(from, to - from)];
        n->in[f.path.substr(from)].data = &f.data;
    }
    const auto both = [](uint8_t* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i), p[7 - i] = (uint8_t)(v >> 8 * i); };
    // the folders' lists (a sector each, short names and long ones), then the files
    std::vector<Node*> folders{ &root };
    for (size_t i = 0; i < folders.size(); i++)
        for (auto& [name, n] : folders[i]->in)
            if (!n.data) folders.push_back(&n);
    uint32_t next = 24;
    for (int names = 0; names < 2; names++)
        for (Node* f : folders) f->sector[names] = next++;
    Bytes iso(next * 2048ull, 0);
    for (Node* f : folders)
        for (auto& [name, n] : f->in)
        {
            if (!n.data) continue;
            n.at = (uint32_t)(iso.size() / 2048);
            iso.insert(iso.end(), n.data->begin(), n.data->end());
            iso.resize((iso.size() + 2047) / 2048 * 2048, 0);
        }
    const auto record = [&](Bytes& to, const std::string& name, uint32_t sector, uint32_t size, uint8_t flags) {
        Bytes r(33, 0);
        both(&r[2], sector), both(&r[10], size);
        r[25] = flags, r[32] = (uint8_t)name.size();
        r.insert(r.end(), name.begin(), name.end());
        if (r.size() & 1) r.push_back(0);
        r[0] = (uint8_t)r.size();
        to.insert(to.end(), r.begin(), r.end());
    };
    for (int names = 0; names < 2; names++)
        for (Node* f : folders)
        {
            Bytes list;
            record(list, std::string(1, '\0'), f->sector[names], 2048, 2), record(list, "\1", f->sector[names], 2048, 2);
            for (auto& [name, n] : f->in)
            {
                std::string text = n.data ? name + ";1" : name;
                if (names)
                {
                    std::string w;
                    for (char c : text) w += '\0', w += c;
                    text = w;
                }
                else
                    for (char& c : text) c = (char)std::toupper((unsigned char)c);
                if (!n.data) record(list, text, n.sector[names], 2048, 2);
                else if (name == big) record(list, text, n.at, 2048, 0x80), record(list, text, n.at + 1, (uint32_t)n.data->size() - 2048, 0);
                else record(list, text, n.at, (uint32_t)n.data->size(), 0);
            }
            CHECK(list.size() <= 2048);
            std::copy(list.begin(), list.end(), iso.begin() + (ptrdiff_t)(f->sector[names] * 2048ull));
        }
    // one more sector, open again; so everything between the lists and it is what a disc has locked
    iso.resize(iso.size() + 2048, 0);
    const uint32_t last = (uint32_t)(iso.size() / 2048) - 1;
    for (int names = 0; names < (wide ? 2 : 1); names++)
    {
        uint8_t* v = &iso[(16 + names) * 2048ull];
        v[0] = names ? 2 : 1;
        std::memcpy(v + 1, "CD001\1", 6);
        both(v + 80, last + 1);
        if (names) std::memcpy(v + 88, "%/E", 3);
        Bytes r;
        record(r, std::string(1, '\0'), root.sector[names], 2048, 2);
        std::copy(r.begin(), r.end(), v + 156);
    }
    uint8_t* end = &iso[(wide ? 18 : 17) * 2048ull];
    end[0] = 255, std::memcpy(end + 1, "CD001\1", 6);
    ::Put(iso, 0, 2, 4), ::Put(iso, 8, 0, 4), ::Put(iso, 12, next - 1, 4), ::Put(iso, 16, last, 4), ::Put(iso, 20, last, 4);
    std::memcpy(&iso[2048], "PlayStation3", 12);
    return iso;
}

// A package with these files. key: null for one as homebrew tools make it. place: where its header has the 16 bytes that it begins from
static Bytes MakePackage(const std::vector<OnDisc>& files, const uint8_t* key, size_t place)
{
    std::vector<OnDisc> all = { { "USRDIR", {} } };
    all.insert(all.end(), files.begin(), files.end());
    Bytes in(all.size() * 0x20, 0);
    const auto block = [&] { in.resize((in.size() + 15) / 16 * 16, 0); };
    for (size_t i = 0; i < all.size(); i++)
    {
        const size_t row = i * 0x20, name = in.size();
        in.insert(in.end(), all[i].path.begin(), all[i].path.end());
        block();
        ::Put(in, row, name, 4), ::Put(in, row + 4, all[i].path.size(), 4), ::Put(in, row + 0x18, 0x80000000u | (i ? 3 : 4), 4);
    }
    for (size_t i = 0; i < all.size(); i++)
    {
        ::Put(in, i * 0x20 + 8, in.size(), 8), ::Put(in, i * 0x20 + 16, all[i].data.size(), 8);
        in.insert(in.end(), all[i].data.begin(), all[i].data.end());
        block();
    }
    Bytes h(0x140, 0);
    std::memcpy(h.data(), "\x7FPKG", 4);
    h[4] = key ? 0x80 : 0, h[7] = 1;
    ::Put(h, 0x14, all.size(), 4), ::Put(h, 0x18, h.size() + in.size() + 0x20, 8), ::Put(h, 0x20, h.size(), 8), ::Put(h, 0x28, in.size(), 8);
    const Bytes noise = ::MadeUp(0x60);
    std::copy(noise.begin(), noise.end(), h.begin() + 0x60);
    std::fill(h.begin() + 0x7F, h.begin() + 0x80, uint8_t(0xFF));   // (so that the counter carries into the byte before)
    // our own steps, not the module's: the counter counted up one by one, the scrambler's block written out anew each time
    Bytes counter(h.begin() + (ptrdiff_t)place, h.begin() + (ptrdiff_t)place + 16);
    for (size_t at = 0; at < in.size(); at += 16)
    {
        uint8_t mask[20] = {};
        if (key)
        {
#if RECOMP_PLAYER_KEYS
            std::memcpy(mask, counter.data(), 16);
            ps3aes::EcbEncrypt(key, mask);
#endif
        }
        else
        {
            Bytes t(counter.begin(), counter.begin() + 8);
            t.insert(t.end(), counter.begin(), counter.begin() + 8), t.insert(t.end(), counter.begin() + 8, counter.end()), t.insert(t.end(), counter.begin() + 8, counter.end());
            t.resize(64, 0);
            ::Put(t, 56, at / 16, 8);
            Sha1_Hash(t.data(), 64, mask);
        }
        for (int i = 0; i < 16; i++) in[at + i] ^= mask[i];
        if (key)
            for (int i = 15; i >= 0 && ++counter[i] == 0; i--) {}
    }
    h.insert(h.end(), in.begin(), in.end());
    h.resize(h.size() + 0x20, 0x11);
    return h;
}
static Data SfoOf(const std::string& title, const std::string& category)
{
    // (TITLE and CATEGORY; the numbers in this file are little end first)
    Data b(20 + 32, 0);
    const auto put = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; i++) b[at + i] = (uint8_t)(v >> 8 * i); };
    put(0, 0x46535000), put(4, 0x101), put(8, 52), put(12, 68), put(16, 2);
    b[20] = 0, b[36] = 6;
    put(24, (uint32_t)title.size() + 1), put(28, 128), put(32, 0), put(40, (uint32_t)category.size() + 1), put(44, 4), put(48, 128);
    const std::string keys("TITLE\0CATEGORY\0\0", 16);
    b.insert(b.end(), keys.begin(), keys.end());
    b.resize(68 + 132, 0);
    std::copy(title.begin(), title.end(), b.begin() + 68), std::copy(category.begin(), category.end(), b.begin() + 68 + 128);
    return b;
}

void locked_test::Ps3()
{
    const Elf elf = MakeElf(DynamicText(), Bytes(0x234, 0x5A)), module = MakeElf(DynamicText(), Bytes(0x300, 0x33));
    const fs::path root = Root() / "ps3";
    Bytes data(300000);
    for (size_t i = 0; i < data.size(); i++) data[i] = (uint8_t)(i * 7 + i / 251);
    // ---- every build: a folder whose program is only wrapped (as homebrew tools do it), or readable
    {
        const fs::path game = root / "Wrapped" / "PS3_GAME";
        const fs::path boot = Write(game / "USRDIR" / "EBOOT.BIN", MakeSelf(elf, SelfSpec{}, 0x8000));
        Write(game / "USRDIR" / "data" / "level 1.bin", data);
        Write(root / "Wrapped" / "PS3_DISC.SFB", Bytes(100, 1));
        CHECK(LockedGame_Is(boot) && Install_GameTitle(boot) == "Wrapped" && Install_OpenError(boot).empty());
        const Installed i = Install(boot);
        CHECK(Good(i, elf.file) && Rom_MainFile(i.to).filename() == "EBOOT.BIN");
        CHECK(Read(i.to / "folder" / "PS3_GAME" / "USRDIR" / "data" / "level 1.bin") == data && !fs::exists(i.to / "folder" / "PS3_DISC.SFB"));
        CHECK(Good(Install(Write(root / "Readable" / "USRDIR" / "EBOOT.BIN", elf.file)), elf.file));
        CHECK(Good(Install(Write(root / "single" / "game.self", MakeSelf(elf, SelfSpec{}, 0x8000))), elf.file));
    }
    // ---- every build: a homebrew package (either place of the header that the descriptions name), an update, damaged ones
    const std::vector<OnDisc> homebrew = { { "PARAM.SFO", SfoOf("Own Package", "HG") }, { "USRDIR/EBOOT.BIN", MakeSelf(elf, SelfSpec{}, 0x8000) }, { "USRDIR/data/a b.bin", data }, { "USRDIR/none.txt", {} } };
    for (const size_t place : { size_t(0x60), size_t(0x80) })
    {
        const fs::path package = Write(root / "packages" / ("Own Package " + std::to_string(place) + ".pkg"), MakePackage(homebrew, nullptr, place));
        CHECK(LockedGame_Is(package) && Install_GameId(package).size() == 11);
        const Installed i = Install(package);
        CHECK(Good(i, elf.file) && Read(i.to / "folder" / "USRDIR" / "data" / "a b.bin") == data && fs::exists(i.to / "folder" / "PARAM.SFO") && i.note.empty());
    }
    {
        std::vector<OnDisc> other = homebrew;
        other[0].data = SfoOf("Own Update", "GD");
        CHECK(Failed(Install(Write(root / "packages" / "update.pkg", MakePackage(other, nullptr, 0x60))), "an update or an add-on"));
        other.erase(other.begin() + 1);
        CHECK(Failed(Install(Write(root / "packages" / "bare.pkg", MakePackage(other, nullptr, 0x60))), "an update or an add-on"));
        other = homebrew, other[2].path = "USRDIR/../../a.bin";
        CHECK(Failed(Install(Write(root / "packages" / "up.pkg", MakePackage(other, nullptr, 0x60))), "damaged"));
        other[2] = homebrew[2], other.push_back({ "USRDIR/DATA/A B.BIN", Bytes(100, 5) });   // (one file for Windows)
        CHECK(Failed(Install(Write(root / "packages" / "twice.pkg", MakePackage(other, nullptr, 0x60))), "damaged"));
        const Bytes good = MakePackage(homebrew, nullptr, 0x60);
        CHECK(Failed(Install(Write(root / "packages" / "cut.pkg", Bytes(good.begin(), good.end() - 5000))), "damaged"));
        uint32_t seed = 5;
        for (int n = 0; n < 200; n++)
        {
            Bytes bad = good;
            for (int k = 0; k < 2; k++) seed = seed * 1103515245u + 12345u, bad[8 + (seed >> 8) % 0x300] ^= (uint8_t)(1 + (seed >> 24) % 255);
            const Installed tried = Install(Write(root / "packages" / ("bad" + std::to_string(n) + ".pkg"), bad));
            CHECK(tried.result == InstallResult::Ok || Failed(tried, ""));
        }
    }
#if RECOMP_PLAYER_KEYS
    NamedKeys keys;
    for (auto& [name, size] : Ps3Plain_KeyNames()) keys[name] = ::MadeUp(size);
    for (int i = 0; i < 16; i++) keys["ps3_np_rap_pbox"][i] = (uint8_t)(i * 7 % 16);   // (an order of 0 to 15)
    SelfSpec app;
    app.compress0 = true, app.erk = keys["ps3_app_0a_erk"].data(), app.riv = keys["ps3_app_0a_riv"].data();
    const Bytes self = MakeSelf(elf, app), sprx = MakeSelf(module, app);

    // ---- a disc game's folder
    const fs::path game = root / "Stars" / "PS3_GAME";
    const fs::path boot = Write(game / "USRDIR" / "EBOOT.BIN", self);
    Write(game / "USRDIR" / "lib" / "part.sprx", sprx);
    Write(game / "USRDIR" / "data.bin", data);
    Bytes odd(500, 9);
    std::memcpy(odd.data(), "SCE\0\0\0\0\2", 8);   // begins like a program and is none: copied as it is
    Write(game / "USRDIR" / "odd.bin", odd);
    Write(game / "PARAM.SFO", Sfo("Made Up\nStars"));
    CHECK(Install_GameTitle(boot) == "Made Up Stars" && Install_GameId(boot).size() == 11 && !Rom_IsFile(boot));
    CHECK(WantsKey(Install(boot), PlayerKey::Ps3));
    NamedKeys wrong = keys;
    wrong["ps3_app_0a_erk"][3] ^= 1;
    CHECK(SaveKeys(PlayerKey::Ps3, wrong) && Failed(Install(boot), Ps3Plain_DecryptMessage(Ps3Decrypt::WrongValues, {})));
    wrong.erase("ps3_app_0a_erk");
    CHECK(SaveKeys(PlayerKey::Ps3, wrong) && Failed(Install(boot), "ps3_app_0a_erk"));
    CHECK(SaveKeys(PlayerKey::Ps3, keys));
    CHECK(Failed(Install(Write(root / "short" / "EBOOT.BIN", Bytes(self.begin(), self.begin() + 0x60))), "is damaged"));
    {
        const Installed i = Install(boot);
        const fs::path in = i.to / "folder" / "PS3_GAME" / "USRDIR";
        CHECK(Good(i, elf.file) && Read(in / "lib" / "part.sprx") == module.file && Read(in / "data.bin") == data && Read(in / "odd.bin") == odd);
        CHECK(!Holds(i.to, keys["ps3_app_0a_erk"]) && Read(boot) == self);
        CHECK(Install(boot, {}, true).result == InstallResult::Canceled);
        // a module that is damaged: refused, and nothing stays
        Bytes bad = sprx;
        bad[0x1F0] ^= 0x40;
        Write(game / "USRDIR" / "lib" / "part.sprx", bad);
        CHECK(Failed(Install(boot), Ps3Plain_DecryptMessage(Ps3Decrypt::WrongValues, {})));
        Write(game / "USRDIR" / "lib" / "part.sprx", sprx);
    }

    // ---- a download: its own licence, beside the game or chosen
    const std::string id = "UP0001-NPUB12345_00-ABCDEFGHIJKLMNOP";
    const Bytes rap = ::MadeUp(16), klic = RapKlic(rap, keys["ps3_np_rap_init"], keys["ps3_np_rap_pbox"], keys["ps3_np_rap_e1"], keys["ps3_np_rap_e2"]);
    SelfSpec np;
    np.programType = 8, np.npdrm = true, np.drmType = 2, np.contentId = id, np.revision = 0x15, np.klic = klic.data();
    np.erk = keys["ps3_npd_15_erk"].data(), np.riv = keys["ps3_npd_15_riv"].data(), np.klicKey = keys["ps3_np_klic_key"].data();
    CHECK(keys["ps3_npd_15_erk"].size() == 32 && keys["ps3_npd_15_riv"].size() == 16);
    const fs::path bought = Write(root / "store" / "NPUB12345" / "USRDIR" / "EBOOT.BIN", MakeSelf(elf, np));
    Write(root / "store" / "NPUB12345" / "PARAM.SFO", Sfo("Bought"));
    Installed i = Install(bought);
    CHECK(Failed(i, "(Bought) needs its licence file", InstallNeeds::Licence));
    InstallAnswers answer;
    answer.licence = Write(root / "licences" / "UP0001-NPUB99999_00-ABCDEFGHIJKLMNOP.rap", ::MadeUp(16));
    CHECK(Failed(Install(bought, answer), "This copy can't be opened here."));
    answer.licence = Write(root / "licences 2" / (id + ".rap"), ::MadeUp(16));   // its name, but another key
    CHECK(Failed(Install(bought, answer), Ps3Plain_DecryptMessage(Ps3Decrypt::WrongValues, {})));
    answer.licence = Write(root / "licences 3" / (id + ".rap"), rap);
    i = Install(bought, answer);
    CHECK(Good(i, elf.file) && !Holds(i.to, rap) && !Holds(i.to, klic));
    Write(root / "store" / (id + ".rap"), rap);   // beside the game: nothing is asked
    CHECK(Good(Install(bought), elf.file));

    // ---- the same download as a package: the value for packages, then the console's and the licence as above
    {
        const std::vector<OnDisc> inside = { { "PARAM.SFO", SfoOf("Bought", "HG") }, { "USRDIR/EBOOT.BIN", MakeSelf(elf, np) }, { "USRDIR/lib/part.sprx", sprx }, { "USRDIR/data.bin", data }, { "USRDIR/more.edat", Bytes(700, 3) } };
        const uint8_t* value = keys[kPs3PackageKey].data();
        const fs::path alone = root / "shop" / "Own Bought (World).pkg", file = Write(alone, MakePackage(inside, value, 0x70));
        CHECK(LockedGame_Is(file) && Install_GameTitle(file) == "Own Bought");
        NoKeys();
        CHECK(WantsKey(Install(file), PlayerKey::Ps3));
        NamedKeys other = keys;
        other.erase(kPs3PackageKey);
        CHECK(SaveKeys(PlayerKey::Ps3, other) && Failed(Install(file), kPs3PackageKey));
        other[kPs3PackageKey] = ::MadeUp(16);
        CHECK(SaveKeys(PlayerKey::Ps3, other) && Failed(Install(file), "doesn't open this package") && SaveKeys(PlayerKey::Ps3, keys));
        // without the licence nothing of the game is written, its data neither
        CHECK(Failed(Install(file), "needs its licence file", InstallNeeds::Licence));
        Installed got = Install(file, answer);
        const auto right = [&](const Installed& g) {
            const fs::path in = g.to / "folder" / "USRDIR";
            return Good(g, elf.file) && Read(in / "lib" / "part.sprx") == module.file && Read(in / "data.bin") == data && Read(in / "more.edat") == Bytes(700, 3) &&
                   g.note.find("USRDIR/more.edat") != std::string::npos && !Holds(g.to, rap) && !Holds(g.to, keys[kPs3PackageKey]);
        };
        CHECK(right(got));
        CHECK(Install(file, answer, true).result == InstallResult::Canceled);
        Write(root / "shop" / (id + ".rap"), rap);
        CHECK(right(Install(file)));
        CHECK(right(Install(Write(root / "shop" / "other place.pkg", MakePackage(inside, value, 0x60)))));
    }

    // ---- a disc's image
    const std::vector<OnDisc> files = { { "PS3_GAME/PARAM.SFO", Sfo("Disc") }, { "PS3_GAME/USRDIR/EBOOT.BIN", self }, { "PS3_GAME/USRDIR/lib/Part One.sprx", sprx },
                                        { "PS3_GAME/USRDIR/data.bin", data }, { "PS3_UPDATE/UPDATE.BIN", Bytes(3000, 7) } };
    for (const bool wide : { false, true })
    {
        const std::string name = wide ? "wide" : "short";
        const Bytes open = MakeDisc(files, wide, "data.bin");
        const fs::path image = Write(root / name / "Own Disc (World).iso", open);
        const auto check = [&](const Installed& got) {
            const fs::path in = got.to / "folder" / "PS3_GAME" / "USRDIR";
            return Good(got, elf.file) && Read(in / (wide ? "data.bin" : "DATA.BIN")) == data &&
                   Read(in / (wide ? "lib/Part One.sprx" : "LIB/PART ONE.SPRX")) == module.file && !fs::exists(got.to / "folder" / "PS3_UPDATE");
        };
        CHECK(LockedGame_Is(image) && Install_GameTitle(image) == "Own Disc" && check(Install(image)));   // (a readable image needs no disc key)
        const Bytes disc_key = ::MadeUp(16);
        Bytes shut = open;
        const std::vector<Ps3DiscRegion> areas = Ps3Disc_Regions(open.data(), 2048);
        size_t locked = 0;
        for (uint32_t s = 0; s < shut.size() / 2048; s++)
            if (Ps3Disc_IsLockedSector(areas, s))
            {
                uint8_t iv[16] = {};
                iv[12] = (uint8_t)(s >> 24), iv[13] = (uint8_t)(s >> 16), iv[14] = (uint8_t)(s >> 8), iv[15] = (uint8_t)s;
                ps3aes::CbcEncrypt(disc_key.data(), 128, iv, &shut[s * 2048ull], 2048);
                locked++;
            }
        CHECK(locked > 100);
        const fs::path folder = root / (name + " locked"), closed = Write(folder / "Own Disc.iso", shut);
        CHECK(Failed(Install(closed), "needs its own disc key", InstallNeeds::DiscKey));
        InstallAnswers given;
        given.discKey = Write(root / "disc keys" / "a.dkey", ::MadeUp(16));
        CHECK(Failed(Install(closed, given), "That disc key doesn't open this disc image. ", InstallNeeds::DiscKey));
        given.discKey = Write(root / "disc keys" / "b.dkey", disc_key);
        const Installed got = Install(closed, given);
        CHECK(check(got) && !Holds(got.to, disc_key));
        std::string hex;
        for (uint8_t b : disc_key)
        {
            char t[3];
            std::snprintf(t, sizeof(t), "%02x", b);
            hex += t;
        }
        Write(folder / "Own Disc.dkey", Bytes(hex.begin(), hex.end()));   // beside the image, under its name: nothing is asked
        CHECK(check(Install(closed)));
        // an image that is cut off, and lists of files with bytes changed: refused or installed, never read past the end
        CHECK(Failed(Install(Write(root / name / "cut.iso", Bytes(open.begin(), open.begin() + 40 * 2048))), "damaged"));
        uint32_t seed = 99;
        for (int n = 0; n < 60; n++)
        {
            Bytes bad = open;
            for (int k = 0; k < 3; k++) seed = seed * 1103515245u + 12345u, bad[24 * 2048 + (seed >> 8) % (10 * 2048)] ^= (uint8_t)(1 + (seed >> 24) % 255);
            const Installed tried = Install(Write(root / name / ("bad" + std::to_string(n) + ".iso"), bad));
            CHECK(tried.result == InstallResult::Ok || Failed(tried, ""));
        }
    }
    NoKeys();
#else
    // (encrypted games are none of the installer's in this build: the row's own sentence says what the file is)
    Bytes locked(0x300, 0);
    std::memcpy(locked.data(), "SCE\0\0\0\0\2\0\x0A", 10);
    const fs::path boot = Write(root / "Locked" / "PS3_GAME" / "USRDIR" / "EBOOT.BIN", locked);
    CHECK(!LockedGame_Is(boot) && Install_GameId(boot).empty() && Install_OpenError(boot).find("locked PlayStation 3 program") != std::string::npos);
    Bytes package(0x200, 0);
    std::memcpy(package.data(), "\x7FPKG\x80\0\0\1", 8);
    const fs::path bought = Write(root / "bought.pkg", package);
    CHECK(!LockedGame_Is(bought) && Install_OpenError(bought).find("package (.pkg)") != std::string::npos);
    const fs::path disc = Write(root / "disc.iso", MakeDisc({ { "PS3_GAME/USRDIR/EBOOT.BIN", locked } }, true));
    CHECK(!LockedGame_Is(disc) && Install_OpenError(disc).find("PlayStation 3 disc") != std::string::npos);
#endif
}
