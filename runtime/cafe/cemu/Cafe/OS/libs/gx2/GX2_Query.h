// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/gx2/GX2_Query.h, commit cf79c58637cd.
// Modified for RecompArch: nothing but this notice.
#pragma once

#define GX2_QUERY_TYPE_OCCLUSION_CPU			0
#define GX2_QUERY_TYPE_OCCLUSION_GPU			2
// 1 and 3 are streamout related?

namespace GX2
{
	void GX2QueryInit();
};
