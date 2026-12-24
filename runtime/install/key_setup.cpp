// SPDX-License-Identifier: GPL-3.0-or-later
// The hub's key-file screens' logic (key_setup.h). Every check goes through player_key.h.
#include "key_setup.h"

std::vector<KeySetupRow> KeySetup_Rows(const std::vector<KeySetupConsole>& consoles)
{
    std::vector<KeySetupRow> rows;
    if (!PlayerKey_Supported()) return rows;   // a build without player keys shows nothing about keys
    for (const KeySetupConsole& c : consoles)
    {
        if (!c.needsKey) continue;
        // consoles that need the same key share its row
        KeySetupRow* row = nullptr;
        for (KeySetupRow& r : rows)
            if (r.key == c.key) row = &r;
        if (row) row->consoles += std::string(", ") + c.name;
        else rows.push_back({ c.key, c.name });
    }
    return rows;
}

bool KeySetup_AnyMissing(const std::vector<KeySetupRow>& rows)
{
    for (const KeySetupRow& r : rows)
        if (!PlayerKey_Have(r.key)) return true;
    return false;
}

const char* KeySetup_StatusText(bool have) { return have ? "Has key file" : "Missing key file"; }
const char* KeySetup_ButtonText(bool have) { return have ? "Replace..." : "Add key file..."; }
