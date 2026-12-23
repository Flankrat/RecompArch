/* SPDX-License-Identifier: GPL-3.0-or-later */
/* For compilers whose system has no strings.h (Microsoft's headers): the two functions the core uses from it. The folder is
 * searched after the system's own (-idirafter), so that a system that has the file uses its own. */
#ifndef RECOMPARCH_PS1_STRINGS_H
#define RECOMPARCH_PS1_STRINGS_H
#include <string.h>
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#endif
