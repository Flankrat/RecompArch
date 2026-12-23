// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_Init.cpp, commit cf79c58637cd.
// Modified for RecompArch: the program's name and arguments come from the loader; registering, preparing and starting coreinit
// (from coreinit.cpp) is in cafe_start.cpp; graphic packs left out.
#include "../cafe_base.h"
#include "../cafe_loader.h"
#include "../common/PPCCallback.h"
#include "coreinit_SysHeap.h"
#include "coreinit_Alarm.h"
#include "coreinit_GHS.h"
#include "coreinit_DynLoad.h"
#include "coreinit_MEM.h"
#include "coreinit_FG.h"

typedef struct
{
	MPTR argv[32];
	uint32be argc;
	char argStorage[0x1000];
}coreinitInit_t;

coreinitInit_t* _coreinitInfo = nullptr;

sint32 argStorageIndex;

void _AddArg(const char* arg, sint32 len)
{
	uint32 argc = _coreinitInfo->argc;

	char* argStorageStr = _coreinitInfo->argStorage + argStorageIndex;
	memcpy(argStorageStr, arg, len);
	argStorageStr[len] = '\0';
	argStorageIndex += (sint32)strlen(arg) + 1;

	_coreinitInfo->argv[argc] = _swapEndianU32(memory_getVirtualOffsetFromPointer(argStorageStr));
	_coreinitInfo->argc = argc+1;
}

void CafeInit()
{
	argStorageIndex = 0;
	_coreinitInfo->argc = 0;
	for (const std::string& arg : cafe::ProgramArguments())
		_AddArg(arg.c_str(), (sint32)arg.size());
	// setup UGQR
	PPCContext* hCPU = cafe::CurrentCpu();
	hCPU->gqr[0 + 2] = 0x00040004;
	hCPU->gqr[0 + 3] = 0x00050005;
	hCPU->gqr[0 + 4] = 0x00060006;
	hCPU->gqr[0 + 5] = 0x00070007;
	coreinit::InitForegroundBucket();
	coreinit::InitSysHeap();
}

struct PreinitUserHeapStruct
{
	MEMPTR<coreinit::MEMHeapBase> heapTempMEM1;
	MEMPTR<coreinit::MEMHeapBase> heapTempFG;
	MEMPTR<coreinit::MEMHeapBase> heapTempMEM2;
};

static CafeStaticVar<PreinitUserHeapStruct> g_preinitUserParam{coreinit::g_coreinitStaticData};

void InitCafeHeaps()
{
	// init default heaps
	g_preinitUserParam->heapTempMEM1 = nullptr;
	g_preinitUserParam->heapTempFG = nullptr;
	g_preinitUserParam->heapTempMEM2 = nullptr;
	coreinit::InitDefaultHeaps(g_preinitUserParam->heapTempMEM1, g_preinitUserParam->heapTempFG, g_preinitUserParam->heapTempMEM2);
	// if __preinit_user export exists in main executable, run it and pass our heaps
	MPTR exportAddr = cafe::ProgramExport("__preinit_user");
	if (exportAddr != MPTR_NULL)
	{
		PPCCoreCallback(exportAddr, &g_preinitUserParam->heapTempMEM1, &g_preinitUserParam->heapTempFG, &g_preinitUserParam->heapTempMEM2);
	}
	// setup heaps
	if (g_preinitUserParam->heapTempMEM1 != nullptr)
		coreinit::MEMSetBaseHeapHandle(0, g_preinitUserParam->heapTempMEM1);
	if (g_preinitUserParam->heapTempFG != nullptr)
		coreinit::MEMSetBaseHeapHandle(8, g_preinitUserParam->heapTempFG);
	if (g_preinitUserParam->heapTempMEM2 != nullptr)
		coreinit::MEMSetBaseHeapHandle(1, g_preinitUserParam->heapTempMEM2);
}

MPTR CoreInitEntry(sint32 argc, MPTR argv)
{
	InitCafeHeaps();
	// do a dummy allocation via the OSDynLoad allocator
	// Watch Dogs relies on this to correctly set up its malloc() allocator
	// must be larger than 0x190 to trigger creation of a new memory segment. But also must not be close to page alignment (0x1000) or else the bug will trigger
	void* dummyAlloc = coreinit::OSDynLoad_AllocatorAlloc(0x500, 0x4);
	if (dummyAlloc)
		coreinit::OSDynLoad_AllocatorFree(dummyAlloc);
	return cafe::ProgramEntry();
}

sint32 _coreinitTitleEntryPoint;

void coreinit_start(PPCContext* hCPU)
{
	_coreinitInfo = (coreinitInit_t*)memory_getPointerFromVirtualOffset(cafe::AllocSystem(sizeof(coreinitInit_t), 32));
	memset(_coreinitInfo, 0, sizeof(coreinitInit_t));

	CafeInit();
	_coreinitTitleEntryPoint = CoreInitEntry(_coreinitInfo->argc, memory_getVirtualOffsetFromPointer(_coreinitInfo->argv));

	RPLLoader_CallEntrypoints();

	// continue at main executable entrypoint
	hCPU->r[4] = memory_getVirtualOffsetFromPointer(_coreinitInfo->argv);
	hCPU->r[3] = _coreinitInfo->argc;
	cafe::CallGuest(*hCPU, _coreinitTitleEntryPoint);
}
