// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_locked_test, the Nintendo 3DS: programs, card images and packages, encrypted or not, and a game with a seed. All made up.
#include "locked_test.h"
#include "../n3ds_key_test/make_n3ds.h"

using namespace locked_test;

void locked_test::N3ds()
{
    const fs::path root = Root() / "n3ds";
    const Bytes plain = MakePlain({});
    // ---- every build: a readable package; a readable program or card image is the row's own
    CHECK(!LockedGame_Is(Write(root / "Plain.cxi", plain)) && Rom_IsFile(root / "Plain.cxi"));
    CHECK(!LockedGame_Is(Write(root / "Card (World).3ds", MakeCard(plain))) && Rom_IsFile(root / "Card (World).3ds"));
    CHECK(Good(Install(root / "Card (World).3ds"), MakeCard(plain)));
    const Installed unpacked = Install(Write(root / "Package.cia", MakeCia(plain, MadeUpKeys(), 0, false)));
    CHECK(Good(unpacked, plain) && NamesKey(root / "Package.cia").empty());
#if RECOMP_PLAYER_KEYS
    const NamedKeys keys = MadeUpKeys();
    const Bytes locked = EncryptNcch(plain, {}, keys);
    const fs::path program = Write(root / "Own Kite (World).cxi", locked), card = Write(root / "Card.cci", MakeCard(locked)),
                   package = Write(root / "Shop.cia", MakeCia(locked, keys, 1, true));
    CHECK(LockedGame_Is(program) && Install_GameTitle(program) == "Own Kite" && LockedGame_Is(card) && LockedGame_Is(package));
    for (const fs::path& file : { program, card, package }) CHECK(WantsKey(Install(file), PlayerKey::N3ds) && NamesKey(file) == "Nintendo 3DS");
    NamedKeys other = keys;
    other["slot0x2CKeyX"][0] ^= 1;
    CHECK(SaveKeys(PlayerKey::N3ds, other) && Failed(Install(program), "These values don't open this game"));
    other.erase("generator");
    CHECK(SaveKeys(PlayerKey::N3ds, other) && Failed(Install(program), "generator"));
    CHECK(SaveKeys(PlayerKey::N3ds, keys) && NamesKey(program).empty() && NamesKey(card).empty() && NamesKey(package).empty());
    for (const fs::path& file : { program, card, package })
    {
        const Bytes& key = keys.at("slot0x2CKeyX");
        Watch watch({ key, Hex(key, true) });
        watch.Start();
        const Installed i = Install(file);
        CHECK(watch.Left() == 0 && Good(i, plain) && !Holds(i.to, keys.at("slot0x2CKeyX")));
        CHECK(Install(file, {}, true).result == InstallResult::Canceled);
    }
    // ---- a game with a seed: asked for once, and the file checked against the game
    How how;
    how.seeded = true, how.method = 1;
    const fs::path game = Write(root / "Seeded.cxi", EncryptNcch(MakePlain(how), how, keys));
    CHECK(Failed(Install(game), "seeddb.bin", InstallNeeds::Seeds));
    const auto seeds = [](const std::string& name) {
        Bytes b(16 + 32, 0);
        b[0] = 1;
        ::Put64(b, 16, kProgramId);
        const std::array<uint8_t, 16> seed = ::MadeUp(name);
        std::copy(seed.begin(), seed.end(), b.begin() + 24);
        return b;
    };
    InstallAnswers answer;
    answer.seeds = Write(root / "seeds" / "a.bin", seeds("another seed"));
    CHECK(Failed(Install(game, answer), "That file doesn't hold this game's seed. ", InstallNeeds::Seeds));
    answer.seeds = Write(root / "seeds" / "b.bin", seeds("seed"));
    CHECK(Install(game, answer).result == InstallResult::Ok);
    Write(root / "seeddb.bin", seeds("seed"));   // beside the game: nothing is asked
    CHECK(Install(game).result == InstallResult::Ok);
    Bytes hurt = locked;
    hurt[hurt.size() - 0x3000 + 5] ^= 1;
    CHECK(Failed(Install(Write(root / "Hurt.cxi", hurt)), "These values don't open this game"));
    NoKeys();
#else
    Bytes marked = plain;
    marked[0x188 + 7] &= (uint8_t)~4;   // (says that it is encrypted, and can't be read)
    for (size_t i = 0x200; i < 0xC00; i++) marked[i] ^= 0x5A;
    CHECK(!LockedGame_Is(Write(root / "Locked.cxi", marked)) && !LockedGame_Is(Write(root / "Locked.3ds", MakeCard(marked))));
#endif
}
