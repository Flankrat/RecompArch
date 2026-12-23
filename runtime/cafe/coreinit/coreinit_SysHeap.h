// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_SysHeap.h, commit cf79c58637cd.
// Modified for RecompArch: includes only.
#pragma once
#include "../cafe_legacy.h"

namespace coreinit
{
	void InitSysHeap();

	void* OSAllocFromSystem(uint32 size, uint32 alignment);
	void OSFreeToSystem(void* ptr);

	void InitializeSysHeap();
}
