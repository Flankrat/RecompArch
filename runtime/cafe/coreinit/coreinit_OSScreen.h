// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_OSScreen.h, commit cf79c58637cd.
// Modified for RecompArch: includes only.
#pragma once
#include "../cafe_legacy.h"

#define OSSCREEN_TV		(0)
#define OSSCREEN_DRC	(1)

namespace coreinit
{
	void OSScreenInit();
	uint32 OSScreenGetBufferSizeEx(uint32 screenIndex);
	void OSScreenSetBufferEx(uint32 screenIndex, uint32 buffer);
	void OSScreenEnableEx(uint32 screenIndex, uint32 isEnabled);
	void OSScreenClearBufferEx(uint32 screenIndex, uint32 color);
	void OSScreenFlipBuffersEx(uint32 screenIndex);
	void OSScreenPutPixelEx(uint32 screenIndex, sint32 x, sint32 y, uint32 color);
	void OSScreenPutFontEx(uint32 screenIndex, sint32 x, sint32 y, const char* str);

	void InitializeOSScreen();
}
