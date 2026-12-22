// SPDX-License-Identifier: GPL-3.0-or-later
// What Mednafen's configure would find, for our three systems (all 64-bit, little-endian). RecompArch.
#pragma once
#define MEDNAFEN_VERSION "1.32.1"
#define MEDNAFEN_VERSION_NUMERIC 0x00103201
#define PACKAGE "mednafen"
#define SIZEOF_CHAR 1
#define SIZEOF_SHORT 2
#define SIZEOF_INT 4
#define SIZEOF_LONG __SIZEOF_LONG__
#define SIZEOF_LONG_LONG 8
#define SIZEOF_OFF_T 8
#define SIZEOF_PTRDIFF_T 8
#define SIZEOF_SIZE_T 8
#define SIZEOF_VOID_P 8
#define SIZEOF_DOUBLE 8
#define MDFN_PSS_STYLE 1
#define LSB_FIRST 1
#define HAVE_GETTIMEOFDAY 1
#define ENABLE_NLS 0
#ifdef _MSC_VER
#include <intrin.h> // __nop
#endif
