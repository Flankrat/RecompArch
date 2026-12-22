// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_Atomic.h, commit cf79c58637cd.
// Modified for RecompArch: includes only.
#pragma once
#include "../cafe_base.h"
#include <atomic>

namespace coreinit
{
	uint32 OSSwapAtomic(std::atomic<uint32be>* mem, uint32 newValue);
	bool OSCompareAndSwapAtomic(std::atomic<uint32be>* mem, uint32 compareValue, uint32 swapValue);
	bool OSCompareAndSwapAtomicEx(std::atomic<uint32be>* mem, uint32 compareValue, uint32 swapValue, uint32be* previousValue);
	uint32 OSAddAtomic(std::atomic<uint32be>* mem, uint32 adder);

	uint64 OSSwapAtomic64(std::atomic<uint64be>* mem, uint64 newValue);
	uint64 OSSetAtomic64(std::atomic<uint64be>* mem, uint64 newValue);
	uint64 OSGetAtomic64(std::atomic<uint64be>* mem);
	uint64 OSAddAtomic64(std::atomic<uint64be>* mem, uint64 adder);
	uint64 OSAndAtomic64(std::atomic<uint64be>* mem, uint64 val);
	uint64 OSOrAtomic64(std::atomic<uint64be>* mem, uint64 val);
	bool OSCompareAndSwapAtomic64(std::atomic<uint64be>* mem, uint64 compareValue, uint64 swapValue);
	bool OSCompareAndSwapAtomicEx64(std::atomic<uint64be>* mem, uint64 compareValue, uint64 swapValue, uint64be* previousValue);

	void InitializeAtomic();
}
