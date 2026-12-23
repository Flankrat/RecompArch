// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_GHS.h, commit cf79c58637cd.
// Modified for RecompArch: includes only.
#pragma once
#include "../cafe_legacy.h"

struct OSThread_t;

namespace coreinit
{
	void PrepareGHSRuntime();
	void __OSTLSFreeForThread(OSThread_t* thread);

	sint32be* __gh_errno_ptr();
	void __gh_set_errno(sint32 errNo);
	sint32 __gh_get_errno();

	void InitializeGHS();
};
