// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: the header Sony's tools put in front of a program ("~PSP"), as far as a file that is not
// encrypted needs it. Which bytes mean what is public (the homebrew toolchain writes such headers).
#pragma once
#include "Common/CommonTypes.h"
struct PSP_Header {
	u8 bytes[0x150];
	const char *Name() const { return (const char *)bytes + 0x0A; }     // 28 characters, not always ended by a 0
};
