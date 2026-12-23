// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_SystemInfo.cpp, commit cf79c58637cd.
// Modified for RecompArch: names of the clocks; the size of core 1's cache corrected (2 MB).
#include "../cafe_base.h"
#include "coreinit_SystemInfo.h"
#include "coreinit_Time.h"

namespace coreinit
{
	CafeStaticVar<OSSystemInfo> g_system_info{coreinit::g_coreinitStaticData};

	const OSSystemInfo& OSGetSystemInfo()
	{
		return *g_system_info.GetPtr();
	}

	void InitializeSystemInfo()
	{
		g_system_info->busClock = Espresso::BUS_CLOCK;
		g_system_info->coreClock = Espresso::CORE_CLOCK;
		g_system_info->ticksSince2000 = OSGetTime();
		g_system_info->l2cacheSize[0] = 512*1024; // 512KB // 512KB
		g_system_info->l2cacheSize[1] = 2*1024*1024; // 2MB
		g_system_info->l2cacheSize[2] = 512*1024; // 512KB
		g_system_info->coreClockToBusClockRatio = 5;
		cafeExportRegister("coreinit", OSGetSystemInfo, LogType::Placeholder);
	}
}
