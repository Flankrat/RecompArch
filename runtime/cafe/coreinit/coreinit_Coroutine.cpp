// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/libs/coreinit/coreinit_Coroutine.cpp, commit cf79c58637cd.
// Modified for RecompArch: a coroutine is a fiber of the PC (cafe_threads.h, SwitchCoroutine), since recompiled code keeps its
// calls on the PC's stack; going on after a switch is therefore done where the switch was made.
#include "../cafe_base.h"
#include "coreinit_Coroutine.h"
#include "../cafe_cpu.h"
#include "../cafe_legacy.h"
#include "../cafe_threads.h"

namespace coreinit
{
	static_assert(sizeof(OSCoroutine) == 0x180);

	static uint32 s_PPCAddrOSSwitchCoroutineAfterOSLoadCoroutine = 0;

	// its address marks a coroutine that was switched away from
	static void NotCalled(PPCContext& __restrict, uint8_t* __restrict) { cafe::GameFailed("The game calls a coroutine's inside itself."); }

	void coreinitExport_OSInitCoroutine(PPCContext* hCPU)
	{
		OSCoroutine* coroutine = (OSCoroutine*)memory_getPointerFromVirtualOffset(hCPU->r[3]);
		coroutine->lr = _swapEndianU32(hCPU->r[4]);
		coroutine->r1 = _swapEndianU32(hCPU->r[5]);
		cafe::ForgetCoroutine(MEMPTR<OSCoroutine>(coroutine).GetMPTR());
		osLib_returnFromFunction(hCPU, 0);
	}

	void coreinitCoroutine_OSSaveCoroutine(OSCoroutine* coroutine, PPCContext* hCPU)
	{
		coroutine->lr = _swapEndianU32(hCPU->lr);
		coroutine->cr = _swapEndianU32(ppc_get_cr(*hCPU));
		coroutine->gqr1 = _swapEndianU32(hCPU->gqr[1]);
		coroutine->r1 = _swapEndianU32(hCPU->r[1]);
		coroutine->r2 = _swapEndianU32(hCPU->r[2]);
		coroutine->r13 = _swapEndianU32(hCPU->r[13]);
		for (sint32 i = 14; i < 32; i++)
			coroutine->gpr[i - 14] = _swapEndianU32(hCPU->r[i]);
		for (sint32 i = 14; i < 32; i++)
		{
			coroutine->fpr[i - 14] = _swapEndianU64(hCPU->f[i].u64);
		}
		for (sint32 i = 14; i < 32; i++)
		{
			coroutine->psr[i - 14] = _swapEndianU64(std::bit_cast<uint64>(hCPU->f[i].ps1));
		}
	}

	void coreinitCoroutine_OSLoadCoroutine(OSCoroutine* coroutine, PPCContext* hCPU)
	{
		hCPU->lr = _swapEndianU32(coroutine->lr);
		ppc_mtcrf(*hCPU, _swapEndianU32(coroutine->cr), 0xFF);
		hCPU->gqr[1] = _swapEndianU32(coroutine->gqr1);
		hCPU->r[1] = _swapEndianU32(coroutine->r1);
		hCPU->r[2] = _swapEndianU32(coroutine->r2);
		hCPU->r[13] = _swapEndianU32(coroutine->r13);
		for (sint32 i = 14; i < 32; i++)
			hCPU->r[i] = _swapEndianU32(coroutine->gpr[i - 14]);
		for (sint32 i = 14; i < 32; i++)
		{
			hCPU->f[i].u64 = _swapEndianU64(coroutine->fpr[i - 14]);
		}
		for (sint32 i = 14; i < 32; i++)
		{
			hCPU->f[i].ps1 = std::bit_cast<double>(_swapEndianU64(coroutine->psr[i - 14]));
		}
	}

	void coreinitExport_OSSwitchCoroutine(PPCContext* hCPU)
	{
		// OSSwitchCoroutine is a wrapper for OSSaveCoroutine + OSLoadCoroutine but it has side effects that we need to care about:
		// r31 is saved and restored via the stack in OSSwitchCoroutine
		// r4 is stored in the r31 field of coroutineCurrent. Injustice: Gods Among Us reads the r31 field and expects it to match coroutineCurrent (0x027183D4 @ EU v16)
		OSCoroutine* coroutineCurrent = MEMPTR<OSCoroutine>(hCPU->r[3]);
		OSCoroutine* coroutineNext = MEMPTR<OSCoroutine>(hCPU->r[4]);
		hCPU->r[1] -= 0x10;
		memory_writeU32(hCPU->r[1]+0xC, hCPU->r[31]);
		memory_writeU32(hCPU->r[1]+0x14, hCPU->lr);
		hCPU->lr = s_PPCAddrOSSwitchCoroutineAfterOSLoadCoroutine;
		hCPU->r[31] = hCPU->r[4];
		coreinitCoroutine_OSSaveCoroutine(coroutineCurrent, hCPU);
		hCPU->r[3] = hCPU->r[31];
		hCPU->r[4] = 1;
		coreinitCoroutine_OSLoadCoroutine(coroutineNext, hCPU);
		// comes back when something switches to coroutineCurrent, with its registers loaded
		cafe::SwitchCoroutine(MEMPTR<OSCoroutine>(coroutineCurrent).GetMPTR(), MEMPTR<OSCoroutine>(coroutineNext).GetMPTR(),
			hCPU->lr == s_PPCAddrOSSwitchCoroutineAfterOSLoadCoroutine);
		// resuming after OSSaveCoroutine
		hCPU->r[31] = memory_readU32(hCPU->r[1]+0xC);
		hCPU->lr = memory_readU32(hCPU->r[1]+0x14);
		hCPU->r[1] += 0x10;
	}

	void coreinitExport_OSSwitchFiberEx(PPCContext* hCPU)
	{
		ppcDefineParamU32(param0, 0);
		ppcDefineParamU32(param1, 1);
		ppcDefineParamU32(param2, 2);
		ppcDefineParamU32(param3, 3);
		ppcDefineParamMPTR(newInstructionPointer, 4);
		ppcDefineParamMPTR(newStackPointer, 5);

		MPTR prevStackpointer = hCPU->r[1];
		hCPU->r[1] = newStackPointer;
		hCPU->r[3] = param0;
		hCPU->r[4] = param1;
		hCPU->r[5] = param2;
		hCPU->r[6] = param3;

		cafe::CallGuest(*hCPU, newInstructionPointer);
		uint32 returnValue = hCPU->r[3];

		hCPU->r[1] = prevStackpointer;

		osLib_returnFromFunction(hCPU, returnValue);
	}

	void InitializeCoroutine()
	{
		osLib_addFunction("coreinit", "OSInitCoroutine", coreinitExport_OSInitCoroutine);
		osLib_addFunction("coreinit", "OSSwitchCoroutine", coreinitExport_OSSwitchCoroutine);
		osLib_addFunction("coreinit", "OSSwitchFiberEx", coreinitExport_OSSwitchFiberEx);

		s_PPCAddrOSSwitchCoroutineAfterOSLoadCoroutine = cafe::MakeCallable(NotCalled);
	}
}
