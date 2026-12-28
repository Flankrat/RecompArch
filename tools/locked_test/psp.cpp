// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_locked_test, the PSP: an encrypted program by itself and in a PBP, and a store game, which is refused. All made up.
#include "locked_test.h"
#include "../psp_key_test/make_psp.h"

using namespace locked_test;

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
#else
    Data marked(0x200, 0);
    std::memcpy(marked.data(), "~PSP", 4);
    CHECK(!LockedGame_Is(Write(root / "EBOOT.BIN", marked)) && !LockedGame_Is(Write(root / "a.pbp", Pbp(marked, {}))));
#endif
}
