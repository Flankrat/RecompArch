// SPDX-License-Identifier: GPL-3.0-or-later
// The hub's key-file screens' logic (key_setup.h). Every check goes through player_key.h.
#include "key_setup.h"

namespace fs = std::filesystem;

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

int KeySetup_ScanFolder(const fs::path& folder, const std::vector<PlayerKey>& keys, std::vector<KeyBytes>& found,
                        const KeySetupScanLimits& limits)
{
    found.assign(keys.size(), {});
    if (!PlayerKey_Supported() || keys.empty()) return 0;
    int count = 0, seen = 0;
    std::error_code ec;
    // (skip_permission_denied: a folder that can't be read is passed over, not an error; links aren't followed)
    fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end && count < (int)keys.size(); it.increment(ec))
    {
        if (it.depth() >= limits.depth) it.disable_recursion_pending();
        std::error_code fe;
        if (it->is_symlink(fe) || !it->is_regular_file(fe)) continue;
        if (++seen > limits.files) break;
        const uintmax_t size = it->file_size(fe);
        if (fe || size == 0 || size > limits.size) continue;
        // try the file as each key not found yet (by its content: names don't matter)
        for (size_t i = 0; i < keys.size(); i++)
        {
            if (!found[i].empty()) continue;
            KeyBytes k;
            if (PlayerKey_ParseFile(keys[i], it->path(), k) && PlayerKey_Check(keys[i], k))
            {
                found[i] = std::move(k);
                count++;
            }
            else PlayerKey_Wipe(k.data(), k.size());
        }
    }
    return count;
}

std::string KeySetup_ScanText(const std::vector<PlayerKey>& keys, const std::vector<KeyBytes>& found)
{
    std::string names;
    for (size_t i = 0; i < keys.size() && i < found.size(); i++)
        if (!found[i].empty()) names += (names.empty() ? "" : ", ") + std::string(PlayerKey_Info(keys[i]).name);
    return names.empty() ? "No key files found in that folder." : "Found: " + names + ".";
}
