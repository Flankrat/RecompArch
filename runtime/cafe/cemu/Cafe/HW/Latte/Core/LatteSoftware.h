// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/HW/Latte/Core/LatteSoftware.h, commit cf79c58637cd.
// Modified for RecompArch: nothing but this notice.
#pragma once

struct LatteReg_t
{
	union
	{
		float f[4];
		uint32 u32[4];
		sint32 s32[4];
	};
};

void LatteSoftware_setupVertexShader(struct LatteFetchShader* fetchShader, void* shaderPtr, sint32 size);
void LatteSoftware_executeVertex(sint32 index);

LatteReg_t& LatteSoftware_getPositionExport();
