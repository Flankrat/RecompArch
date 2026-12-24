// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_locked_test, the PSP: an encrypted program by itself and in a PBP, and a store game, which is refused. All made up.
#include "locked_test.h"
#include "../psp_key_test/make_psp.h"

#include "../disc_test/make_discs.h"

using namespace locked_test;

// A PSP disc's image: ISO 9660 with these files (upper case names)
struct OnDisc { std::string path; Data data; };
static Data MakeDisc(const std::vector<OnDisc>& files, const char* system = "PSP GAME")
{
    struct Node { std::map<std::string, Node> in; const Data* data = nullptr; uint32_t sector = 0; };
    Node root;
    for (const OnDisc& f : files)
    {
        Node* n = &root;
        size_t from = 0;
        for (size_t to; (to = f.path.find('/', from)) != std::string::npos; from = to + 1) n = &n->in[f.path.substr(from, to - from)];
        n->in[f.path.substr(from)].data = &f.data;
    }
    Data iso(20 * 2048, 0);
    std::vector<Node*> all{ &root };
    for (size_t i = 0; i < all.size(); i++)
    {
        all[i]->sector = (uint32_t)(iso.size() / 2048);
        if (all[i]->data) iso.insert(iso.end(), all[i]->data->begin(), all[i]->data->end());
        else iso.resize(iso.size() + 2048, 0);
        iso.resize((iso.size() + 2047) / 2048 * 2048, 0);
        for (auto& [name, n] : all[i]->in) all.push_back(&n);
    }
    iso.resize(iso.size() + 100 * 2048, 0);
    const auto both = [](uint8_t* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i), p[7 - i] = (uint8_t)(v >> 8 * i); };
    const auto record = [&](uint8_t* p, const std::string& name, const Node& n) {
        p[0] = (uint8_t)((34 + name.size()) & ~size_t(1)), p[32] = (uint8_t)name.size(), p[25] = n.data ? 0 : 2;
        both(p + 2, n.sector), both(p + 10, n.data ? (uint32_t)n.data->size() : 2048);
        std::memcpy(p + 33, name.data(), name.size());
        return p + p[0];
    };
    for (const Node* n : all)
    {
        if (n->data) continue;
        uint8_t* p = &iso[n->sector * 2048ull];
        p = record(p, std::string(1, '\0'), *n), p = record(p, "\1", *n);
        for (const auto& [name, child] : n->in) p = record(p, name, child);
    }
    uint8_t* v = &iso[16 * 2048];
    std::memcpy(v, "\1CD001\1", 7), std::memset(v + 8, ' ', 64), std::memcpy(v + 8, system, std::strlen(system));
    both(v + 80, (uint32_t)(iso.size() / 2048));
    record(v + 156, std::string(1, '\0'), root);
    return iso;
}

static Data Pbp(const Data& program, const Data& last)
{
    Data b(0x28, 0);
    std::memcpy(b.data(), "\0PBP", 4);
    const uint32_t from = 0x28, to = (uint32_t)(0x28 + program.size());
    for (int i = 0; i < 8; i++)
        for (int k = 0; k < 4; k++) b[8 + 4 * i + k] = (uint8_t)((i == 7 ? to : from) >> 8 * k);
    b.insert(b.end(), program.begin(), program.end());
    b.insert(b.end(), last.begin(), last.end());
    return b;
}

void locked_test::Psp()
{
    const fs::path root = Root() / "psp";
#if RECOMP_PLAYER_KEYS
    Data elf(0x400, 0);
    for (size_t i = 0; i < elf.size(); i++) elf[i] = (uint8_t)(i * 13 + 5);
    std::memcpy(elf.data(), "\x7F" "ELF", 4), std::memcpy(elf.data() + 0x100, "OwnModule", 10);
    const NamedKeys keys = MadeUp();
    const Data locked = EncryptType2(elf, keys, "OwnModule");
    const fs::path boot = Write(root / "disc" / "EBOOT.BIN", locked), pbp = Write(root / "Own Kite.pbp", Pbp(locked, {}));
    CHECK(LockedGame_Is(boot) && LockedGame_Is(pbp) && Install_GameTitle(pbp) == "Own Kite" && !LockedGame_Is(Write(root / "open.pbp", Pbp(elf, {}))));
    CHECK(WantsKey(Install(boot), PlayerKey::Psp) && WantsKey(Install(pbp), PlayerKey::Psp));
    NamedKeys other = keys;
    other["psp_prx_drmkeys_6XX_1"][3] ^= 1;
    CHECK(SaveKeys(PlayerKey::Psp, other) && Failed(Install(boot), PspPlain_DecryptMessage(PspDecrypt::WrongValues, {})));
    CHECK(SaveKeys(PlayerKey::Psp, keys));
    {
        const Data& key = keys.at("psp_prx_drmkeys_6XX_1");
        Watch watch({ key, Hex(key, true) });
        watch.Start();
        const Installed one = Install(boot), two = Install(pbp);
        CHECK(watch.Left() == 0 && Good(one, elf) && Good(two, elf));
    }
    // a store game holds a disc: refused before the key file or a licence is even looked at
    Data store(0x200, 0);
    std::memcpy(store.data(), "NPUMDIMG", 8), std::memcpy(store.data() + 0x10, "UP0000-NPUZ00000_00-OWNGAMEOWNGAME00", 36);
    const fs::path bought = Write(root / "store.pbp", Pbp(locked, store));
    CHECK(LockedGame_Is(bought) && Failed(Install(bought), "PlayStation Store"));
    NoKeys();
    CHECK(Failed(Install(bought), "PlayStation Store"));
    // a readable BOOT.BIN beside the disc's program needs no key file
    Write(root / "disc 2" / "BOOT.BIN", elf);
    CHECK(Good(Install(Write(root / "disc 2" / "EBOOT.BIN", locked)), elf));
    // ---- a disc: the image as it is, the readable program beside it, and which other programs stay encrypted
    const std::vector<OnDisc> files = { { "PSP_GAME/PARAM.SFO", Sfo("Own Disc") }, { "PSP_GAME/SYSDIR/EBOOT.BIN", locked }, { "PSP_GAME/SYSDIR/BOOT.BIN", Data(0x400, 0) },
                                        { "PSP_GAME/SYSDIR/UPDATE/EBOOT.BIN", locked }, { "PSP_GAME/USRDIR/MODULE/SOUND.PRX", locked }, { "PSP_GAME/USRDIR/OPEN.PRX", elf }, { "PSP_GAME/USRDIR/DATA.BIN", Data(90000, 7) } };
    const Data image = MakeDisc(files);
    const fs::path disc = Write(root / "images" / "Own Disc (World).iso", image);
    CHECK(LockedGame_Is(disc) && Install_GameTitle(disc) == "Own Disc" && Install_GameId(disc).size() == 11);
    CHECK(WantsKey(Install(disc), PlayerKey::Psp));
    CHECK(SaveKeys(PlayerKey::Psp, other) && Failed(Install(disc), PspPlain_DecryptMessage(PspDecrypt::WrongValues, {})) && SaveKeys(PlayerKey::Psp, keys));
    Installed whole;
    {
        const Data& key = keys.at("psp_prx_drmkeys_6XX_1");
        Watch watch({ key, Hex(key, true) });
        watch.Start();
        whole = Install(disc);
        CHECK(watch.Left() == 0);
    }
    CHECK(Good(whole, image, &elf) && whole.note.find("MODULE/SOUND.PRX") != std::string::npos && whole.note.find("OPEN.PRX") == std::string::npos && whole.note.find("EBOOT") == std::string::npos);
    CHECK(Rom_MainFile(whole.to) == whole.to / "image" / "Own Disc (World).iso" && !Holds(whole.to, keys.at("psp_kirk_kirk1_key")));
    CHECK(Install(disc, {}, true).result == InstallResult::Canceled);
    // the same disc packed another way is the same game
    const Data packed = make_discs::Cso(image, make_discs::Pack::Cso, 2048, 0);
    const fs::path cso = Write(root / "images" / "Packed.cso", packed);
    CHECK(LockedGame_Is(cso) && Install_GameId(cso) == Install_GameId(disc) && Good(Install(cso), packed, &elf));
    // a disc with a readable BOOT.BIN needs no key file; a disc that is readable, another system's or a film isn't ours
    std::vector<OnDisc> more = files;
    more[2].data = elf;
    NoKeys();
    CHECK(Good(Install(Write(root / "images" / "Boot.iso", MakeDisc(more))), MakeDisc(more), &elf));
    more[1].data = elf;
    CHECK(!LockedGame_Is(Write(root / "images" / "open.iso", MakeDisc(more))) && !LockedGame_Is(Write(root / "images" / "film.iso", MakeDisc(files, "UMD VIDEO"))) &&
          !LockedGame_Is(Write(root / "images" / "other.iso", MakeDisc(files, "PLAYSTATION"))) && !LockedGame_Is(Write(root / "images" / "bare.iso", MakeDisc({ files[0] }))));
    CHECK(SaveKeys(PlayerKey::Psp, keys));
    uint32_t seed = 3;
    for (int n = 0; n < 100; n++)
    {
        Data bad = image;
        for (int k = 0; k < 3; k++) seed = seed * 1103515245u + 12345u, bad[20 * 2048 + (seed >> 8) % (12 * 2048)] ^= (uint8_t)(1 + (seed >> 24) % 255);
        const Installed tried = Install(Write(root / "images" / ("bad" + std::to_string(n) + ".iso"), bad));
        CHECK(tried.result == InstallResult::Ok || Failed(tried, ""));
    }
    NoKeys();
#else
    Data marked(0x200, 0);
    std::memcpy(marked.data(), "~PSP", 4);
    CHECK(!LockedGame_Is(Write(root / "EBOOT.BIN", marked)) && !LockedGame_Is(Write(root / "a.pbp", Pbp(marked, {}))));
    // a disc: only one whose BOOT.BIN is readable
    Data elf(0x400, 0);
    std::memcpy(elf.data(), "\x7F" "ELF", 4);
    CHECK(!LockedGame_Is(Write(root / "a.iso", MakeDisc({ { "PSP_GAME/SYSDIR/EBOOT.BIN", marked } }))));
    const Data image = MakeDisc({ { "PSP_GAME/SYSDIR/BOOT.BIN", elf }, { "PSP_GAME/SYSDIR/EBOOT.BIN", marked } });
    CHECK(Good(Install(Write(root / "b.iso", image)), image, &elf));
#endif
}
