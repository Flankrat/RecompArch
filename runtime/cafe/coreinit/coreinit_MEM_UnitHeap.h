// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_MEM_UnitHeap.h, commit cf79c58637cd.
// Modified for RecompArch: includes only.
#pragma once
#include "../cafe_legacy.h"
#include "coreinit_MEM.h"

namespace coreinit
{
	struct MEMUnitHeapBlock
	{
		MEMPTR<MEMUnitHeapBlock> nextBlock;
	};
	static_assert(sizeof(MEMUnitHeapBlock) == 4);

	struct MEMUnitHeap : public MEMHeapBase
	{
		/* +0x34 */ uint32 padding034;
		/* +0x38 */ uint32 padding038;
		/* +0x3C */ uint32 padding03C;
		/* +0x40 */ MEMPTR<MEMUnitHeapBlock> firstFreeBlock;
		/* +0x44 */ uint32be blockSize;
	};
	static_assert(sizeof(MEMUnitHeap) == 0x48);

	MEMHeapBase* MEMCreateUnitHeapEx(void* memStart, uint32 heapSize, uint32 memBlockSize, uint32 alignment, uint32 createFlags);
	void* MEMDestroyUnitHeap(MEMHeapHandle hHeap);
}
