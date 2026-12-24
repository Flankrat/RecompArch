// SPDX-License-Identifier: GPL-3.0-or-later
// Built into every console library (cmake/library_consoles.cmake), not into the program: which version of the program the
// library was built with. The program compares it with its own and writes a difference into the log (family_library.h).
#include "family/family.h"
#include "version.h"

extern "C" RA_FAMILY_EXPORT const char* ra_family_build() { return g_version; }
