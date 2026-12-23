// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/HW/Latte/Common/ShaderSerializer.h, commit cf79c58637cd.
// Modified for RecompArch: the two functions are written anew in cafe_shader_cache.cpp, without the dictionary.
#pragma once
#include "util/helpers/Serializer.h"

namespace Latte
{
	void SerializeShaderProgram(void* shaderProg, uint32 size, MemStreamWriter& memWriter);
	bool DeserializeShaderProgram(std::vector<uint8>& progData, MemStreamReader& memReader);
};
