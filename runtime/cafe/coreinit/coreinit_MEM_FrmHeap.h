// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_MEM_FrmHeap.h, commit cf79c58637cd.
// Modified for RecompArch: includes only.
#pragma once
#include "../cafe_legacy.h"
#include "coreinit_MEM.h"

namespace coreinit
{
	struct MEMFrmHeapRecordedState
	{
		uint32be id;
		MEMPTR<void> allocationHead;
		MEMPTR<void> allocationTail;
		MEMPTR<MEMFrmHeapRecordedState> prevRecordedState;
	};
	static_assert(sizeof(MEMFrmHeapRecordedState) == 0x10);

	struct MEMFrmHeap : MEMHeapBase
	{
		/* +0x34 */ uint32be ukn34;
		/* +0x38 */ uint32be ukn38;
		/* +0x3C */ uint32be ukn3C;
		/* +0x40 */ MEMPTR<void> allocationHead;
		/* +0x44 */ MEMPTR<void> allocationTail;
		/* +0x48 */ MEMPTR<MEMFrmHeapRecordedState> recordedStates;
	};
	static_assert(sizeof(MEMFrmHeap) == 0x4C);

	enum class FrmHeapMode : uint32
	{
		Head = (1 << 0),
		Tail = (1 << 1),
		All = (Head | Tail),
	};

	MEMFrmHeap* MEMCreateFrmHeapEx(void* memStart, uint32 size, uint32 createFlags);
	void* MEMDestroyFrmHeap(MEMFrmHeap* frmHeap);

	void* MEMAllocFromFrmHeapEx(MEMFrmHeap* frmHeap, uint32 size, sint32 alignment);
	void MEMFreeToFrmHeap(MEMFrmHeap* frmHeap, FrmHeapMode mode);

	void InitializeMEMFrmHeap();
}
ENABLE_BITMASK_OPERATORS(coreinit::FrmHeapMode);
