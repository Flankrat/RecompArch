// SPDX-License-Identifier: GPL-3.0-or-later
// The keys built into the program (manifest.h BuiltInKeys), a file of its own so the tests can
// link their own throwaway keys instead.
#include "manifest.h"

namespace update
{
const std::vector<PublicKey>& BuiltInKeys()
{
    static const std::vector<PublicKey> keys = [] {
        struct Line
        {
            const char* hex;
            bool spare;
        };
        static const Line kLines[] = {
// (RECOMP_UPDATE_KEYS_FILE: a developer's test build with throwaway keys, from CMake; the
// packaging scripts never set it)
#ifdef RECOMP_UPDATE_KEYS_FILE
#include RECOMP_UPDATE_KEYS_FILE
#else
#include "update_keys.inc"
#endif
            { nullptr, false },   // (the end; an array can't be empty)
        };
        std::vector<PublicKey> out;
        for (const Line* l = kLines; l->hex; l++)
        {
            PublicKey k;
            // a line that can't be read still counts, as a key nothing is signed with: a mistake
            // here stops updates instead of quietly allowing unsigned ones
            if (!KeyFromHex(l->hex, l->spare, k)) k.id = "unreadable";
            out.push_back(k);
        }
        return out;
    }();
    return keys;
}
}   // namespace update
