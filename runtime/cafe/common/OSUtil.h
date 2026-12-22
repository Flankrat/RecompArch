// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/OS/common/OSUtil.h, commit cf79c58637cd.
// Modified for RecompArch: the wrappers are functions of the kind recompiled code calls (PPCContext, memory) and charge the call to
// the thread's time; logging of calls left out; registering goes to cafe::AddExport.
#pragma once
#include <tuple>

class cafeExportParamWrapper
{
public:
	template <typename T>
	static void getParamWrapper(PPCContext* hCPU, int& gprIndex, int& fprIndex, T& v)
	{
		if constexpr (std::is_pointer_v<T>)
		{
			uint32be addr;
			if (gprIndex >= 8)
				addr = memory_readU32(hCPU->r[1] + 8 + (gprIndex - 8) * 4);
			else
				addr = hCPU->r[3 + gprIndex];

			using TPtr = std::remove_pointer_t<T>;
			v = MEMPTR<TPtr>(addr).GetPtr();
			gprIndex++;
		}
		else if constexpr (std::is_base_of_v<MEMPTRBase, T>)
		{
			uint32be addr;
			if (gprIndex >= 8)
				addr = memory_readU32(hCPU->r[1] + 8 + (gprIndex - 8) * 4);
			else
				addr = hCPU->r[3 + gprIndex];

			v = addr.value();
			gprIndex++;
		}
		else if constexpr (std::is_enum_v<T>)
		{
			using TEnum = std::underlying_type_t<T>;
			getParamWrapper<TEnum>(hCPU, gprIndex, fprIndex, (TEnum&)v);
		}
		else if constexpr (std::is_integral_v<T>)
		{
			if constexpr (sizeof(T) == sizeof(uint64))
			{
				gprIndex = (gprIndex + 1)&~1;
				if (gprIndex >= 8)
					v = (T)memory_readU64(hCPU->r[1] + 8 + (gprIndex - 8) * 4);
				else
					v = (T)(((uint64)hCPU->r[3 + gprIndex]) << 32) | ((uint64)hCPU->r[3 + gprIndex + 1]);

				gprIndex += 2;
			}
			else
			{
				if (gprIndex >= 8)
					v = (T)memory_readU32(hCPU->r[1] + 8 + (gprIndex - 8) * 4);
				else
					v = (T)hCPU->r[3 + gprIndex];

				gprIndex++;
			}
		}
		else if constexpr (std::is_floating_point_v<T>)
		{
			v = (T)hCPU->f[1 + fprIndex].f64;
			fprIndex++;
		}
		else
		{
			static_assert(!sizeof(T), "a parameter of this kind is not supported");
		}
	}

	template<typename T>
	static void setReturnResult(PPCContext* hCPU, T r)
	{
		if constexpr (std::is_pointer_v<T>)
		{
			hCPU->r[3] = MEMPTR(r).GetMPTR();
		}
		else if constexpr (std::is_reference_v<T>)
		{
			hCPU->r[3] = MEMPTR(&r).GetMPTR();
		}
		else if constexpr (std::is_enum_v<T>)
		{
			using TEnum = std::underlying_type_t<T>;
			setReturnResult<TEnum>(hCPU, (TEnum)r);
		}
		else if constexpr (std::is_integral_v<T>)
		{
			if constexpr(sizeof(T) == 8)
			{
				const auto t = static_cast<uint64>(r);
				hCPU->r[3] = (uint32)(t >> 32); // high
				hCPU->r[4] = (uint32)(t); // low
			}
			else
			{
				hCPU->r[3] = (uint32)r;
			}
		}
		else
		{
			static_assert(!sizeof(T), "a result of this kind is not supported");
		}
	}

};

template<typename T>
T cafeExportGetParamWrapper(PPCContext* hCPU, int& gprIndex, int& fprIndex)
{
	T v;
	cafeExportParamWrapper::getParamWrapper(hCPU, gprIndex, fprIndex, v);
	return v;
}

template <typename R, typename ... Args>
static std::tuple<Args...> cafeExportBuildArgTuple(PPCContext* hCPU, R(fn)(Args...))
{
	int gprIndex = 0;
	int fprIndex = 0;
	return std::tuple<Args...>{ cafeExportGetParamWrapper<Args>(hCPU, gprIndex, fprIndex)... };
}


#define cafeExportRegister(__libname, __func, __logtype) \
	cafe::AddExport(__libname, #__func, &cafeCallableExportWrapper<__func>)

#define cafeExportRegisterFunc(__func, __libname, __funcname, __logtype) \
	cafe::AddExport(__libname, __funcname, &cafeCallableExportWrapper<__func>)

template<auto fn>
void cafeCallableExportWrapper(PPCContext& __restrict ctx, uint8_t* __restrict)
{
	PPCContext* hCPU = &ctx;
	auto tup = cafeExportBuildArgTuple(hCPU, fn);
	if constexpr (!std::is_void_v<decltype(std::apply(fn, tup))>)
	{
		// has non-void return type
		decltype(auto) result = std::apply(fn, tup);
		cafeExportParamWrapper::setReturnResult<decltype(std::apply(fn, tup))>(hCPU, result);
	}
	else
	{
		// return type is void
		std::apply(fn, tup);
	}
	cafe::ChargeCall(ctx);
}

template<auto fn>
MPTR makeCallableExport()
{
	return cafe::MakeCallable(&cafeCallableExportWrapper<fn>);
}
