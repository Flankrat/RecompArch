// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_OSScreen.cpp, commit cf79c58637cd.
// Modified for RecompArch: the letters are RecompArch's own (cafe_font.h); a finished picture goes to cafe_screen.h; letters over
// the edge are cut off instead of written past the buffer; a screen shows at most one picture in a sixtieth of a second.
#include "../cafe_base.h"
#include "../cafe_font.h"
#include "../cafe_screen.h"
#include "../cafe_threads.h"
#include "coreinit_OSScreen.h"
#include "coreinit_Scheduler.h"

namespace coreinit
{

	struct
	{
		sint32 x;
		sint32 y;
		sint32 pitch;
	}screenSizes[2] =
	{
		{ 1280, 720, 1280}, // TV
		{ 896, 480, 896 } // DRC (values might be incorrect)
	};

	struct
	{
		uint32 buffer;
		bool isEnabled;
		uint32 flipRequestCount;
		uint64 nextPicture; // when the television or the GamePad begins its next picture, in cycles
		const uint8* shown; // the buffer flipped to, not handed on yet; null: it is
	}screens[2];

	void* currentScreenBasePtr[2] = { 0 };

	void _OSScreen_Clear(uint32 screenIndex, uint32 color)
	{
		if (!currentScreenBasePtr[screenIndex])
			return;

		uint32* output = (uint32*)currentScreenBasePtr[screenIndex];
		sint32 sizeInPixels = screenSizes[screenIndex].pitch * screenSizes[screenIndex].y;
		color = _swapEndianU32(color);
		for (sint32 i = 0; i < sizeInPixels; i++)
		{
			*output = color;
			output++;
		}
	}

	void OSScreenInit()
	{
		// todo - init VI registers?
	}

	void OSScreenShutdown()
	{
		screens[0].isEnabled = screens[1].isEnabled = false;
	}

	uint32 OSScreenGetBufferSizeEx(uint32 screenIndex)
	{
		cemu_assert(screenIndex < 2);
		uint32 bufferSize = screenSizes[screenIndex].pitch * screenSizes[screenIndex].y * 4 * 2;
		return bufferSize;
	}

	void _updateCurrentDrawScreen(sint32 screenIndex)
	{
		uint32 screenDataSize = screenSizes[screenIndex].pitch * screenSizes[screenIndex].y * 4;

		if ((screens[screenIndex].flipRequestCount & 1) != 0)
			currentScreenBasePtr[screenIndex] = memory_getPointerFromVirtualOffset(screens[screenIndex].buffer + screenDataSize);
		else
			currentScreenBasePtr[screenIndex] = memory_getPointerFromVirtualOffset(screens[screenIndex].buffer);
	}

	void OSScreenSetBufferEx(uint32 screenIndex, uint32 buffer)
	{
		cemu_assert(screenIndex < 2);
		screens[screenIndex].buffer = buffer;
		_updateCurrentDrawScreen(screenIndex);
	}

	void OSScreenEnableEx(uint32 screenIndex, uint32 isEnabled)
	{
		cemu_assert(screenIndex < 2);
		screens[screenIndex].isEnabled = isEnabled != 0;
	}

	void OSScreenClearBufferEx(uint32 screenIndex, uint32 color)
	{
		cemu_assert(screenIndex < 2);
		_OSScreen_Clear(screenIndex, color);
	}

	// A screen begins a picture 60 times a second, however often a program flips: it shows what was flipped to last.
	// The program itself isn't held up: no source describes a wait (wiiubrew: a buffer swap; wut, Cemu: nothing).
	constexpr uint64 kEachPicture = Espresso::CORE_CLOCK / 60;

	static void _ShowFlipped(void* argument) // under the scheduler lock
	{
		const uint32 screenIndex = (uint32)(size_t)argument;
		auto& screen = screens[screenIndex];
		if (!screen.shown)
			return;
		cafe::ShowPicture((cafe::Screen)screenIndex, screenIndex == OSSCREEN_DRC ? 854 : screenSizes[screenIndex].x, screenSizes[screenIndex].y, screenSizes[screenIndex].pitch, screen.shown);
		screen.shown = nullptr;
		screen.nextPicture = cafe::Cycles() + kEachPicture;
	}

	void OSScreenFlipBuffersEx(uint32 screenIndex)
	{
		cemu_assert(screenIndex < 2);
		__OSLockScheduler();
		if (currentScreenBasePtr[screenIndex] && screens[screenIndex].isEnabled)
		{
			auto& screen = screens[screenIndex];
			const bool waits = screen.shown != nullptr; // (its event is on its way already)
			screen.shown = (const uint8*)currentScreenBasePtr[screenIndex];
			if (!waits && cafe::Cycles() >= screen.nextPicture)
				_ShowFlipped((void*)(size_t)screenIndex);
			else if (!waits)
				cafe::AddEvent(screen.nextPicture, _ShowFlipped, (void*)(size_t)screenIndex);
		}
		screens[screenIndex].flipRequestCount++;
		_updateCurrentDrawScreen(screenIndex);
		__OSUnlockScheduler();
	}

	void OSScreenPutPixelEx(uint32 screenIndex, sint32 x, sint32 y, uint32 color)
	{
		if (screenIndex >= 2)
			return;
		if (currentScreenBasePtr[screenIndex] && x >= 0 && x < screenSizes[screenIndex].x && y >= 0 && y < screenSizes[screenIndex].y)
		{
			*(uint32*)((uint8*)currentScreenBasePtr[screenIndex] + (x + y * screenSizes[screenIndex].pitch) * 4) = _swapEndianU32(color);
		}
	}

	const char* osScreenCharset = "!\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~";

	sint32 _getOSScreenFontCharIndex(char c)
	{
		const char* charset = osScreenCharset;
		while (*charset)
		{
			if (*charset == c)
			{
				return (sint32)(charset - osScreenCharset);
			}
			charset++;
		}
		return -1;
	}

	void OSScreenPutFontEx(uint32 screenIndex, sint32 x, sint32 y, const char* str)
	{
		// characters are:
		// 16 x 32 (including the margin)
		// with a margin of 4 x 8

		if (y < 0)
		{
			debug_printf("OSScreenPutFontEx: y has invalid value\n");
			return;
		}

		sint32 px = x * 16;
		sint32 py = y * 24;
		sint32 initialPx = px;

		while (*str)
		{
			sint32 charIndex = _getOSScreenFontCharIndex(*str);
			if (*str == (uint8)'\n')
			{
				px = initialPx;
				py += 24;
				str++;
				continue;
			}
			if (charIndex >= 0)
			{
				// (five by seven points, each two wide and three high)
				for (sint32 fy = 0; fy < 21; fy++)
				{
					for (sint32 fx = 0; fx < 10; fx++)
					{
						if ((kScreenFont[charIndex][fy / 3] >> (4 - fx / 2)) & 1)
							OSScreenPutPixelEx(screenIndex, px + 3 + fx, py + 2 + fy, 0xFFFFFFFF);
					}
				}
			}
			px += 16;
			str++;
		}
	}

	void InitializeOSScreen()
	{
		memset(screens, 0, sizeof(screens));
		currentScreenBasePtr[0] = currentScreenBasePtr[1] = nullptr;
		cafeExportRegister("coreinit", OSScreenInit, LogType::Placeholder);
		cafeExportRegister("coreinit", OSScreenShutdown, LogType::Placeholder);
		cafeExportRegister("coreinit", OSScreenGetBufferSizeEx, LogType::Placeholder);
		cafeExportRegister("coreinit", OSScreenSetBufferEx, LogType::Placeholder);
		cafeExportRegister("coreinit", OSScreenEnableEx, LogType::Placeholder);
		cafeExportRegister("coreinit", OSScreenClearBufferEx, LogType::Placeholder);
		cafeExportRegister("coreinit", OSScreenFlipBuffersEx, LogType::Placeholder);
		cafeExportRegister("coreinit", OSScreenPutPixelEx, LogType::Placeholder);
		cafeExportRegister("coreinit", OSScreenPutFontEx, LogType::Placeholder);
	}
}
