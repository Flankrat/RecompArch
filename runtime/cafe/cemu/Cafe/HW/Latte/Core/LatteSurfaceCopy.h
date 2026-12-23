// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/HW/Latte/Core/LatteSurfaceCopy.h, commit cf79c58637cd.
// Modified for RecompArch: nothing but this notice.
#pragma once

struct LatteSurfaceCopyParam
{
	// effective parameters (with mip index baked into them)
	MPTR physDataAddr; // points to actual mip
	uint32 swizzle;
	Latte::E_GX2SURFFMT surfaceFormat;
	sint32 heightInTexels;
	uint32 pitch;
	Latte::E_DIM dim;
	Latte::E_GX2TILEMODE tilemode;
	sint32 aa;
	sint32 sliceIndex;
};

struct LatteSurfaceCopyRect
{
	uint32 x;
	uint32 y;
	uint32 width; // in pixels
	uint32 height;
};

void LatteSurfaceCopy_copySurfaceNew(const LatteSurfaceCopyParam& src, const LatteSurfaceCopyParam& dst, const LatteSurfaceCopyRect& rect);
