// SPDX-License-Identifier: GPL-3.0-or-later
// Joins wiiu_plain.h to player_key.h: the stored Wii U key file, the check before one is saved, and the "key file is
// needed" words the hub knows. (wiiu_plain.cpp itself knows no PlayerKey, so recomparch_wiiu_install works without it.)
#include "wiiu_plain.h"
#include "player_key.h"

WiiuOpenResult WiiuPlain_InstallWithKeyFile(const std::filesystem::path& picked, const std::filesystem::path& out,
                                           const uint8_t* discKey, const WiiuLimits& limits, uint64_t titleId)
{
    struct Keys
    {
        KeyBytes stored;
        std::string text;
        NamedKeys values;
        ~Keys()   // (wiped however the install ends)
        {
            PlayerKey_Wipe(stored.data(), stored.size());
            PlayerKey_Wipe(text.data(), text.size());
            PlayerKey_WipeNamed(values);
        }
    } k;
    bool have = false;
    // a decrypted game never needs the key file: it isn't even read then
    const bool encrypted = WiiuPlain_Detect(picked) != WiiuSource::Plain;
#if RECOMP_PLAYER_KEYS && defined(RECOMP_WIIU_KEY_TEST)
    if (encrypted && wiiu_test::g_step) wiiu_test::g_step("keys", {});   // (the test sees whether the key file is read)
#endif
    if (encrypted && PlayerKey_Load(PlayerKey::WiiU, k.stored))
    {
        std::string error;
        // (by address: from two iterators over bytes some versions of the C++ library, GCC 13's among them, make a string
        // beside it first, which nobody overwrites)
        k.text.assign((const char*)k.stored.data(), k.stored.size());
        have = PlayerKey_ParseNamed(k.text, k.values, error);   // (always: PlayerKey_Load took its form)
    }
    WiiuOpenResult r = WiiuPlain_Install(picked, out, have ? &k.values : nullptr, discKey, limits, titleId);
    if (r.what == WiiuOpen::AskKeyFile && !have)
        r.message = PlayerKey_NeededError(PlayerKey::WiiU, "This Wii U game");   // (PlayerKey_IsMissingError knows it)
    return r;
}

// Set wherever this file is linked in, as psp_plain.cpp does for the PSP
[[maybe_unused]] static const bool g_wiiuValueCheckSet = (PlayerKey_SetValueCheck(PlayerKey::WiiU, WiiuPlain_CheckValues), true);
