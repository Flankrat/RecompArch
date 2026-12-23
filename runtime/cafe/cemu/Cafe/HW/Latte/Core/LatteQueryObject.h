// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/HW/Latte/Core/LatteQueryObject.h, commit cf79c58637cd.
// Modified for RecompArch: nothing but this notice.
#pragma once

class LatteQueryObject
{
public:
	virtual bool getResult(uint64& numSamplesPassed) = 0;
	virtual void begin() = 0;
	virtual void end() = 0;

	uint32 index{};
	bool queryEnded{}; // set to true once the query is ended, but the result may not be available for some time after this
	uint64 queryEventStart{};
	uint64 queryEventEnd{};
};
