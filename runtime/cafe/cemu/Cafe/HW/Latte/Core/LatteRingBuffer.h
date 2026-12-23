// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/HW/Latte/Core/LatteRingBuffer.h, commit cf79c58637cd.
// Modified for RecompArch: nothing but this notice.
#pragma once

typedef struct
{
	uint8* data;
	sint32 size;
	sint32 writeIndex;
}LatteRingBuffer_t;

LatteRingBuffer_t* LatteRingBuffer_create(uint8* data, uint32 size);
uint8* LatteRingBuffer_allocate(LatteRingBuffer_t* rb, sint32 size, sint32 alignment);
