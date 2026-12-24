// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/HW/Latte/Core/LatteRingBuffer.cpp, commit cf79c58637cd.
// Modified for RecompArch: nothing but this notice.
#include "Cafe/HW/Latte/Core/LatteRingBuffer.h"

LatteRingBuffer_t* LatteRingBuffer_create(uint8* data, uint32 size)
{
	LatteRingBuffer_t* rb = (LatteRingBuffer_t*)malloc(sizeof(LatteRingBuffer_t));
	rb->data = data;
	rb->size = size;
	rb->writeIndex = 0;
	return rb;
}

uint8* LatteRingBuffer_allocate(LatteRingBuffer_t* rb, sint32 size, sint32 alignment)
{
#ifdef CEMU_DEBUG_ASSERT
	cemu_assert_debug(size < rb->size);
#endif
	// align
	rb->writeIndex = (rb->writeIndex + alignment - 1)&~(alignment-1);
	// handle wrap-around
	if ((rb->writeIndex + size) >= rb->size)
		rb->writeIndex = 0;
	// allocate range
	uint8* data = rb->data + rb->writeIndex;
	rb->writeIndex += size;
	return data;
}
