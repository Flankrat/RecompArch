// SPDX-License-Identifier: GPL-3.0-or-later
// For recomparch_cng_test: the Windows SHA-1 wrapper compiled with the CNG hash calls replaced by cng_fault.h's.
#include "cng_fault.h"
#include "../../runtime/platform/win32/sha1.cpp"
