// SPDX-License-Identifier: GPL-3.0-or-later
// Libraries for recomparch_library_console_test, one per TEST_ switch: a good one; `old`: serves only another interface version;
// `table`: gives a table of another version; `empty`: exports nothing of ours; `broken`: its table has no start function.
#include "family/family.h"
#include "platform/save_gate.h"

#include <cstdio>

#ifdef TEST_empty
extern "C" RA_FAMILY_EXPORT int nothing_of_ours() { return 0; }
#else
extern "C" RA_FAMILY_EXPORT const char* ra_family_build() { return "1.2.3 test"; }
extern "C" RA_FAMILY_EXPORT SaveGate* ra_family_saves() { return &g_saveGate; }
extern "C" RA_FAMILY_EXPORT const RaFamily* ra_family_get(uint32_t abi)
{
    static RaFamily f{};
    f.struct_size = sizeof(f);
    f.abi = RA_FAMILY_ABI;
    f.id = "good";
    f.name = "Good";
    f.probe = [](const RaHost*, const RaGameInfo*) { return 1; };
    f.open = [](const RaHost*, const RaGameInfo* game, char* err, size_t size) -> RaGame*   // (plays nothing, and says so)
    {
        std::snprintf(err, size, "%s is no good game", game->disc_image);
        return nullptr;
    };
    f.start = f.stop = [](RaGame*) { return RA_OK; };
    f.pause = [](RaGame*, int) { return RA_OK; };
    f.state = [](RaGame*) { return RA_STATE_RUNNING; };
#ifdef TEST_table
    f.abi = RA_FAMILY_ABI + 1;
#endif
#ifdef TEST_broken
    f.start = nullptr;
#endif
#ifdef TEST_old
    return abi == RA_FAMILY_ABI + 1 ? &f : nullptr;
#else
    return abi == RA_FAMILY_ABI ? &f : nullptr;
#endif
}
#endif
