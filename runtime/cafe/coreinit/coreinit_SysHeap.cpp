// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_SysHeap.cpp, commit cf79c58637cd.
// Modified for RecompArch: the heap's memory comes from cafe::AllocSystem; set up again for each game.
#include "../cafe_base.h"
#include "coreinit_SysHeap.h"
#include "coreinit_MEM_ExpHeap.h"

namespace coreinit
{
	coreinit::MEMHeapHandle _sysHeapHandle = MPTR_NULL;
	sint32 _sysHeapAllocCounter = 0;
	sint32 _sysHeapFreeCounter = 0;
	MEMPTR<void> heapBaseAddress = nullptr;

	void* OSAllocFromSystem(uint32 size, uint32 alignment)
	{
		_sysHeapAllocCounter++;
		return coreinit::MEMAllocFromExpHeapEx(_sysHeapHandle, size, alignment);
	}

	void OSFreeToSystem(void* ptr)
	{
		_sysHeapFreeCounter++;
		coreinit::MEMFreeToExpHeap(_sysHeapHandle, ptr);
	}

	void InitSysHeap()
	{
		uint32 sysHeapSize = 8 * 1024 * 1024; // actual size is unknown
		heapBaseAddress = memory_getPointerFromVirtualOffset(cafe::AllocSystem(sysHeapSize, 0x1000));
		_sysHeapHandle = coreinit::MEMCreateExpHeapEx(heapBaseAddress.GetPtr(), sysHeapSize, MEM_HEAP_OPTION_THREADSAFE);
		_sysHeapAllocCounter = 0;
		_sysHeapFreeCounter = 0;
	}

	void InitializeSysHeap()
	{
		cafeExportRegister("coreinit", OSAllocFromSystem, LogType::CoreinitMem);
		cafeExportRegister("coreinit", OSFreeToSystem, LogType::CoreinitMem);
	}

}
