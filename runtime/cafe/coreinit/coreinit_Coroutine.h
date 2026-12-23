// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_Coroutine.h, commit cf79c58637cd.
// Modified for RecompArch: the file is wrapped for our includes.
#pragma once
#include "../cafe_legacy.h"

namespace coreinit
{
	struct OSCoroutine
	{
		/* +0x00 */ uint32 lr;
		/* +0x04 */ uint32 cr;
		/* +0x08 */ uint32 gqr1;
		/* +0x0C */ uint32 r1;  // stack pointer
		/* +0x10 */ uint32 r2;
		/* +0x14 */ uint32 r13;
		/* +0x18 */ uint32 gpr[18];
		uint64 fpr[18];
		uint64 psr[18];
	};

	static_assert(sizeof(OSCoroutine) == 0x180);

	void InitializeCoroutine();
}
