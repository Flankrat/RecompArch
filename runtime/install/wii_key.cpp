// SPDX-License-Identifier: GPL-3.0-or-later
#include "wii_key.h"

#include <nod.h>

bool WiiKey_Save(const KeyBytes& key, std::string& error)
{
    if (!PlayerKey_Save(PlayerKey::Wii, key, error)) return false;
    nod_set_common_key(false, 0, key.data());
    return true;
}

void WiiKey_Apply()
{
    KeyBytes k;
    if (PlayerKey_Load(PlayerKey::Wii, k)) nod_set_common_key(false, 0, k.data());
    PlayerKey_Wipe(k.data(), k.size());
}
