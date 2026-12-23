// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/gx2/GX2_Blit.h, commit cf79c58637cd.
// Modified for RecompArch: nothing but this notice.
#pragma once

namespace GX2
{
	enum class GX2ClearFlags : uint32
	{
		CLEAR_DEPTH = 0x01, // clear depth to given clear value
		CLEAR_STENCIL = 0x02, // clear stencil to given stencil clear value
		SET_DEPTH_REG = 0x04, // 
		SET_STENCIL_REG = 0x08,
	};

	void GX2BlitInit();
}
ENABLE_BITMASK_OPERATORS(GX2::GX2ClearFlags);
