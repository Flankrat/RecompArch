/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The build takes this in before each of BlastEm's files (cmake/blastem.cmake): it reports every odd access of a
 * game on the terminal, which for some programs means thousands of lines a second in the hub's log. */
#ifndef RECOMPARCH_SEGA_QUIET_H
#define RECOMPARCH_SEGA_QUIET_H
#include <stdio.h>
#undef printf
#undef puts
#undef fprintf
#define printf(...) ((int)0)
#define puts(text) ((int)0)
#define fprintf(...) ((int)0)
#endif
