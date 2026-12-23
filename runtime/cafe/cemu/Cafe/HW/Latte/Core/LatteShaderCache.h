// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/HW/Latte/Core/LatteShaderCache.h, commit cf79c58637cd.
// Modified for RecompArch: nothing but this notice.
#pragma once

uint32 LatteShaderCache_getShaderCacheExtraVersion(uint64 titleId);
uint32 LatteShaderCache_getPipelineCacheExtraVersion(uint64 titleId);
