// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_FG.h, commit cf79c58637cd.
// Modified for RecompArch: includes only.
#pragma once
#include "../cafe_legacy.h"

namespace coreinit
{
	void __OSClearCopyData();
	uint32 __OSGetCopyDataSize();
	uint8* __OSGetCopyDataPtr();
	bool __OSAppendCopyData(uint8* data, sint32 length);
	bool __OSResizeCopyData(sint32 length);

	bool OSGetForegroundBucket(MEMPTR<void>* offset, uint32be* size);
	bool OSGetForegroundBucketFreeArea(MEMPTR<void>* offset, uint32be* size);

	void InitForegroundBucket();

	void InitializeFG();
}
