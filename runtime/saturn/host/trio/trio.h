// SPDX-License-Identifier: GPL-3.0-or-later
// The few trio calls Mednafen's Saturn code makes, on the C library (RecompArch).
#pragma once
#include <cstdarg>
#include <cstdio>
#define trio_snprintf snprintf
#define trio_vsnprintf vsnprintf
#define trio_vprintf vprintf
#define trio_printf printf
#define trio_fprintf fprintf
#define trio_vfprintf vfprintf
#define trio_sscanf sscanf
#define trio_sprintf sprintf
