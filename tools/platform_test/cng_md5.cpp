// SPDX-License-Identifier: GPL-3.0-or-later
// For recomparch_cng_test: the Windows MD5 wrapper compiled with the CNG hash calls replaced by cng_fault.h's.
#include "cng_fault.h"
#include "../../runtime/platform/win32/md5.cpp"
