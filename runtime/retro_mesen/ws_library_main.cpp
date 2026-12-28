// SPDX-License-Identifier: GPL-3.0-or-later
// What recomparch_ws, the library beside the program, exports (family.h)
#include "retro_mesen/ws_family.h"

extern "C" RA_FAMILY_EXPORT const RaFamily* ra_family_get(uint32_t host_abi) { return Ws_Family(host_abi); }
