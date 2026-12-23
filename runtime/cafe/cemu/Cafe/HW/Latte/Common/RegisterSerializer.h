// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/HW/Latte/Common/RegisterSerializer.h, commit cf79c58637cd.
// Modified for RecompArch: nothing but this notice.
#pragma once
#include "util/helpers/Serializer.h"

namespace Latte
{
	struct GPUCompactedRegisterState
	{
		static constexpr int const NUM_REGS = 1854;

		// tied to g_gpuRegSerializerMapping_v1
		uint32 rawArray[NUM_REGS];
	};

	// convert GPU register state into compacted representation. Stores almost all registers, excluding ALU consts
	void StoreGPURegisterState(const LatteContextRegister& contextRegister, GPUCompactedRegisterState& registerStateOut);
	void LoadGPURegisterState(LatteContextRegister& contextRegisterOut, const GPUCompactedRegisterState& registerState);

	void SerializeRegisterState(GPUCompactedRegisterState& regState, MemStreamWriter& memWriter);
	bool DeserializeRegisterState(GPUCompactedRegisterState& regState, MemStreamReader& memReader);
}
