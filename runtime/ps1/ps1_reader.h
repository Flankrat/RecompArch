/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_reader.h: what ps1_machine.c needs of ps1_reader.c. */
#ifndef RECOMPARCH_PS1_READER_H
#define RECOMPARCH_PS1_READER_H

#include "ps1_machine.h"

struct CDAccess;
struct CDAccess* ps1_reader_new(const Ps1DiscReader* from); /* the core frees it. NULL: a table of contents no CD has, or no memory */

#endif
